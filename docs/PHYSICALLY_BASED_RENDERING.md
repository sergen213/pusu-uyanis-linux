# Scene lighting and exposure

For the Vulkan ray-traced lighting presets (`rt_quality=1` through `5`), use `hdr_tonemapping=1` and `gamma=1` for a neutral presentation. To compare lighting changes, start with `auto_exposure=0`, `exposure_ev=0` and bloom off. A change of +1 EV doubles the linear scene signal before tone mapping; −1 EV halves it. The manual adjustment works with or without metering.

## What the camera measures

`rt_debug=21` displays exposure-relative false color: blue at four stops below middle gray, green near middle gray, red at four stops above. Enable auto exposure to include the adapted meter.

`auto_exposure=1` enables two small GPU passes in [the Vulkan compositor](../src/renderer_vulkan_quality.cpp). The input is the resolved FP16 world image, after FSR when active, before bloom and the final interface overlay. The meter samples a 64×64 grid regardless of the display resolution. Each 4×4 tile averages the base-2 logarithm of linear luminance (RGB weights 0.2126, 0.7152 and 0.0722). Bounding luminance to 1/256 through 16 limits the influence of black pixels and bright emitters. A second pass reduces the 16×16 tiles to one exposure value. No scene pixels are read back to the CPU.

The target correction is 60% of the distance in stops from the geometric mean to 18% gray, limited to ±2 stops. Partial compensation keeps a dark room darker than a bright exterior. These are relative scene values, not calibrated lux or display nits. Small isolated light sources can fall between grid samples.

`adaptation_speed` is a rate in inverse seconds (0.01–20, default 1.5). Each ordinary frame blends toward the target by `1 − exp(−speed × elapsed_seconds)` in stops. At the default, a steady change closes about 78% of the gap in one second. The clock is the scene tick: a paused scene or generated frame does not accelerate adaptation. A first frame, camera cut, level change, loading screen, gap over 500 ms or recreated render target starts directly at the new reading. Switching off the meter or entering a debug view discards the previous reading.

## Highlight roll-off and output

The [display transform](../src/shaders/vulkan/post.frag) leaves exposed black, midtones and peaks up to 0.6 unchanged. Above 0.6, the peak `p` maps to `1 − 0.16 / (p − 0.2)`. This joins the linear range without a slope change. A single RGB scale preserves channel ratios before a gradual blend toward neutral at extreme brightness. In contrast to the legacy per-channel `c / (1 + c)` curve, one bright channel does not independently bend the hue. The transform uses no cinematic color grade or lifted black point.

The result is sRGB encoded and receives the user's gamma adjustment. Native UI is composited afterward in HDR-tone-mapping mode, including on generated frames. Legacy quality, non-ray-traced rendering and the original display-history effect retain their existing transforms. **HDR here describes the lighting buffer.** The [swapchain](../src/renderer_vulkan.cpp) presents 8-bit SDR in the nonlinear sRGB color space, not HDR10 or scRGB.

For diagnostics, `rt_debug=1` through `19` bypass bloom, exposure, the display curve, sRGB encoding and gamma; display values outside 0–1 clip. `rt_debug=20` instead records each scene channel as `log2(1 + 16 × max(channel, 0)) / 8`. To recover an approximate linear value from an unsaturated normalized code `v`, use `(2^(8v) − 1) / 16`. Codes at 1 cannot distinguish values at or above 15.9375. Use native scale without FSR or UI when comparing scene samples; 8-bit quantization still applies.
