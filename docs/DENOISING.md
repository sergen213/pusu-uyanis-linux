# Vulkan lighting history and denoising

For filtered ambient occlusion (AO) and diffuse global illumination (GI), enable `ray_tracing`, `ray_ao`, `ray_ao_filter`, `ray_gi` and `ray_gi_filter` on Vulkan. To compare against fixed sampling, keep AO and GI on and turn off both filters. Turning off AO also removes the temporal guide for GI. `ray_gi_filter` alone does nothing.

## Which signals use history?

- **AO and indirect diffuse.** The [receiver pass](../src/renderer_vulkan.cpp) traces eligible static world surfaces at internal resolution. Real-time physical modes vary hemisphere directions across pixels, not frames. Reference sampling still advances, and legacy AO retains its rotation. Joint mode shares the first intersection but computes local occlusion and incoming indirect light separately. With only the AO filter enabled, GI still uses the unfiltered path. The [material pass](../src/shaders/vulkan/physical_surface.glsl) applies the filtered signals before display mapping; AO affects the residual baked term, not the new direct light.
- **Direct light and soft shadows.** [Emitter sampling](../src/shaders/vulkan/physical_direct.glsl) uses a repeatable pixel-dependent pattern in real-time modes. Visibility is evaluated at the current pose. No temporal shadow mask is reused. This avoids stale visibility in this pass, but a moving silhouette can cross a different subset of the samples each frame.
- **Specular.** Reflections use current-frame directions and hits, not the diffuse guide. A reflection can move even if its receiving surface is stationary. The receiver has neither reflected-object motion nor a specular hit-distance history. A later color upscaler can still affect reflections.
- **Missing guide.** Moving or deforming geometry, uncovered samples and guide mismatches use current-frame shading. Outside the guide, real-time [transport](../src/shaders/vulkan/transport.glsl) uses fixed sample patterns. [Reference captures](../checks/lighting_reference.py) deliberately vary samples and average a frozen scene; they do not demonstrate live temporal stability.

## What counts as the same surface?

1. The [raster pass](../src/renderer_vulkan_raster.cpp) checks depth and material alpha coverage. Ineligible depth writers mask the receiver behind them. The physical shader starts marked animated or view-dependent materials at age one. The guide identifies geometry, not a full material or lighting revision.
2. The [receiver shader](../src/shaders/vulkan/ray_query.glsl) rejects invalid or out-of-frustum projections and UV displacement above 0.12. History must match geometry ID, have geometric normal dot product above 0.985 and agree with predicted clip W within `clamp(0.003 × W, 0.03, 1.0)`. Legacy uses four bilinear taps with at least 0.25 total surviving weight. Real-time physical lighting checks one nearest pixel, using the current coordinates at an unchanged projection.
3. Motion and rest now use the same rule. Trace fresh paths and keep the previous result within one encoded RGB step and three joint visibility steps of the new sample. Repeating that constraint leaves the result unchanged. Visibility changes above 0.15 reset history. Age is capped at four above 0.075 and otherwise at 24. Qualities 1–3 share the work across static receivers with half the joint diffuse samples (minimum one), regardless of history availability. Animated receivers start fresh.
4. A 3×3 neighborhood covers nine angular strata. Physical center, axial and diagonal weights start at 1.5, 1.375 and 1; legacy uses 4, 2 and 1. Geometry rejection precedes visibility and radiance weighting. Physical GI retains at least 65% of each accepted neighbor's AO weight, so one bright central ray cannot suppress the whole neighborhood. The spatial result is **not** written back as history.

Two alternating single-sample RGBA32F images and separate depth attachments keep reads off the active attachment. At 3840×2160 internal, the two color images alone require about 253 MiB (`32 × width × height` bytes), excluding allocation overhead. The receiver pass includes raster work and tracing; the final gather runs in scene shading. Neither interval by itself measures the cost of denoising.

### Reading a guide capture

AO-only uses R = age + visibility/2, G = signed clip W, B = packed octahedral normal, A = geometry ID + 1. Zero ID means no receiver. Lighting compares absolute W; a negative W excludes color reuse by the [separate temporal scaler](../src/shaders/vulkan/post.frag).

Joint mode packs exact integers into R, B and A. Their low 16 bits contain age and visibility (5 + 11 bits over visibility 0.70–1.00), normal (8 + 8 bits) and ID + 1 respectively. The largest encodable geometry ID is 65,534. The high bytes hold diffuse R, G and B. Decode each as `range × (byte / 255)²`: **1.0 for physical transport, 0.20 for legacy**. The encoder clamps before quantizing. Bright indirect samples can saturate even in an HDR scene. The [legacy probe](../checks/ao_filter.py) uses 0.20; its numbers are not physical-mode measurements.

## Motion, resets and diagnostics

[FSR motion](FSR_INPUTS.md) is a separate input: unjittered previous minus current UV, Y down. [Pose matching](../src/renderer_vulkan_fsr_inputs.hpp) uses the previous submitted world-space vertices of each matching part, including skinned and rigid motion. Lighting ID, geometry, topology and vertex count must agree. Invalid motion gets zero displacement and high reactivity. Interpolated presents are not additional poses. The AO/GI guide does **not** follow moving characters with these vectors.

The [frame path](../src/renderer_vulkan.cpp) invalidates receiver continuity across loading, resource or target recreation, missed acquisition, out-of-date presentation and relevant lighting or projection changes. Camera reuse requires a gap of at most 500 ms, translation below 44 world units, unchanged reference FOV and near plane, and both forward and up axes within about 30°. These are heuristics, not explicit recognition of every scripted cut. Gamma, bloom and manual exposure changes affect post-processed interpolation, not the light stored in the receiver.

For `rt_quality` 1–4, hold **one** `rt_debug` value through a sequence; changing views resets history. Enable the guide before interpreting views 16–18.

- **6:** Camera reprojection of the current position, not the previous-pose FSR attachment.
- **16:** `clamp((age − 1) / 11, 0, 1)` for an accepted center. This measures age, not confidence in the diffuse RGB estimate.
- **17:** Ten times the standard deviation of accepted local AO visibility, from the weighted first and second moments of the spatial gather. It is not temporal radiance variance. A flat region, unsupported center or isolated center can all read zero.
- **18:** Zero-confidence pixels, including disocclusions, resets, first samples and missing guides. It cannot distinguish those causes by itself.

## Alternatives reviewed, not integrated

The [local source comparison](RENDERING_AUDIT.md) separates approaches that need different data. Eti Yami validates individual sun-history taps. Kabus 22 clips each signal independently. FIFA 99 clips at trace resolution. Chicken Run separates direct terms and moments. İKV keeps diffuse and reflection histories apart. Toyota supplies previous vertices for motion. Hot Rod's raster shadow filtering is not a ray denoiser.

- [SVGF](https://research.nvidia.com/publication/2017-07_spatiotemporal-variance-guided-filtering-real-time-reconstruction-path-traced) uses spatiotemporal luminance variance to drive several spatial scales. The local AO statistic here is diagnostic only. An equivalent compute path would need previous moments and intermediate images, not just a larger blur radius.
- [FidelityFX Denoiser 1.3](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/denoiser/) expects packed tile visibility for shadows; reflections need separate radiance, variance, roughness, depth hierarchy and tile data. Pusu's forward shader combines those contributions before output. The [standalone source notice](https://github.com/GPUOpen-Effects/FidelityFX-Denoiser/blob/master/LICENSE.txt) is distinct from the [selected FSR source set](FSR_SDK.md); the upscaler build does not supply these passes.
- [NRD](https://github.com/NVIDIA-RTX/NRD) supports Vulkan, but REBLUR/RELAX expect separated signals with appropriate hit distances and motion, depth and normal/roughness inputs. The packed guide is not a substitute. Its [RTX SDK license](https://github.com/NVIDIA-RTX/NRD/blob/master/LICENSE.txt) includes distribution and attribution conditions. No NRD source or binaries are included here.
- **Adaptive and checkerboard tracing** need an explicit distinction between a skipped ray, a measured miss and an invalid receiver. Sparse updates also need current coverage at newly exposed edges. The present age and variance views do not schedule rays. [Reservoir reuse](https://research.nvidia.com/publication/2020-07_spatiotemporal-reservoir-resampling-real-time-ray-tracing-dynamic-direct) resamples light candidates, not filtered RGB. It would require candidate identity, weights and visibility validation across changes to the light list.

See [known issues and isolation checks](RENDERING_KNOWN_ISSUES.md) before interpreting a change in noise as an improvement in accuracy.
