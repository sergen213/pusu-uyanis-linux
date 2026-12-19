# AMD FSR 3.1.6 for Vulkan

## Build

The optional compute integration uses AMD's [FSR SDK v2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0) source release. Its [upscaler](../third_party/fidelityfx/upscalers/fsr3/include/ffx_fsr3upscaler.h) and [interpolator](../third_party/fidelityfx/framegeneration/fsr3/include/ffx_frameinterpolation.h) both report 3.1.6. The SDK package and component version numbers follow separate schemes.

1. Use a Linux DXC build with SPIR-V support. The tested compiler was Microsoft's [v1.10.2611](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611) archive `linux_dxc_2026_11_25.x86_x64.tar.gz`, SHA-256 `71ee050836a94a9086dd8dfae37c7aa82e7bec55743f4601c3c38d6fb648f005`. Keep its adjacent libraries available. DXC is a build tool only.
2. Configure and build in the normal native environment.

```sh
cmake -G Ninja -S . -B build-fsr -DCMAKE_BUILD_TYPE=Release \
  -DPUSU_FSR3=ON -DPUSU_DXC=/absolute/path/to/bin/dxc
cmake --build build-fsr --target pusu-game
```

3. A new CMake cache defaults to enabled when `dxc` is discoverable. Use `-DPUSU_FSR3=OFF` to build without DXC. In that configuration the device probe reports FSR unavailable and the existing rendering modes remain selectable. Reconfigure with the explicit option when changing an existing cache.

## Provenance and redistribution

All 107 AMD source files under [third_party/fidelityfx](../third_party/fidelityfx) were selected from `Kits/FidelityFX` at commit [7539ae8b6568ad29ed78a753404351daf3b5cca7](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX). Each downloaded file was checked against its upstream Git blob ID, its individual permissive notice and the source exceptions in the [AMD license manifest](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/license.md). The binary-only terms elsewhere in that manifest are outside this selected source set. The native build includes no prebuilt AMD binaries, ML models, Windows components or AMD swapchain replacement. Preserve the individual source notices and [license](../third_party/fidelityfx/LICENSE.txt). CMake installs that notice as `share/doc/pusu/FidelityFX-LICENSE.txt` when enabled.

[SOURCE.txt](../third_party/fidelityfx/SOURCE.txt) lists upstream Git blob ID, local SHA-256 and relative path. To verify the local source set run the following from the repository root.

```sh
(cd third_party/fidelityfx && awk '{print $2 "  " $3}' SOURCE.txt | sha256sum -c -)
```

The Linux [wrapper](../src/fsr_vk.cpp), [compatibility header](../third_party/fidelityfx/linux.hpp) and [compiler driver](../tools/fsr_shaders.py) are project code. The implementation uses AMD's 3.1.6 component APIs directly.

### Changes to AMD source

- Normalized source line endings and trailing whitespace. The host components call the Vulkan resource-size query directly, omit generated Windows build metadata and use floating-point absolute value in the CPU Lanczos tables. The internal blob reader uses the project's zlib. The opaque context capacity accommodates Linux's wider `wchar_t` while retaining AMD's size assertions.
- The Vulkan backend aligns its context array to its declared 32-byte boundary, budgets the padding, disables unused swapchain callbacks, uses ASCII SDK labels and selects portable FP32 permutations without forcing subgroup width or assuming optional device extensions were enabled.
- The Vulkan backend's shared descriptor pool (block marked `pusu: descriptor pool sized for the effects we build` in `backend/vk/ffx_vk.cpp`) is sized for the passes Pusu builds: 640 sets and 5120 descriptors of each type per effect context instead of 512 resources × 200 passes × 40 sets per context, and the sampler entry is listed once. AMD's size made RADV reserve 2000 MiB of video memory with frame generation; see [FSR video memory](FSR.md#video-memory).
- HLSL atomic image targets specify `r32ui`. The RGBA8 interpolation destination receives all four channels with opaque alpha, while inpainting confidence stays in a separate mask. Unqualified storage images require both formatless read and write support. The build selects shared-memory SPD to avoid a compute-derivatives extension requirement. Optical flow additionally uses compute subgroup arithmetic.

### Integration boundaries

The compiler driver builds 22 upscaler variants across SDR and HDR, 11 interpolation passes and 7 optical-flow passes. Equal SPIR-V binaries share storage. At build time it reads SPIR-V names and bindings to create the component lookup tables. The Vulkan backend uses immutable samplers beginning at binding 320. The current selection uses render-resolution, unjittered UV motion (previous minus current), standard infinite-far depth and a separate reactive mask. The API defaults the view-space conversion to one metre per unit pending calibration against authored Pusu dimensions. This is a rendering assumption.

The host owns presentation, pacing and HUD composition. The wrapper records commands on one queue and shares the upscaler's reconstructed depth, dilated depth and motion. It uses the SDK's independent optical flow and frame interpolation dispatches on the SDR HUD-free source. Reset or discontinuity invalidates history. Generated presentations must be counted separately from native frames. This integration targets one Vulkan device at a time because the SDK maintains process-global device data.

## Validation

A local compute-only harness on a Radeon RX 7900 XTX with RADV reproduced two initial failures in Khronos validation. The first optical-flow dispatch consumed the shared images' undefined-state flags. Passing the original descriptors onward repeated first-use transitions. Re-querying the shared images after dispatch fixes that layout mismatch. The RGBA8 store fix above removes the second validation error. Sanitizers also identified misaligned SDK memory on an alternate allocator.

The private harness recorded four 640×360 to 1280×720 frames per mode with synchronization validation. GCC 16 upscaling, GCC 16 interpolation, Clang 23 upscaling, Clang 23 interpolation and ASan/UBSan finished without reported errors after the fixes. These checks use controlled images and only exercise compute resource lifetimes and dispatch. Use the [game replay](../checks/fsr.py) for actual imported scene evidence. Other vendors and presentation quality require separate checks.
