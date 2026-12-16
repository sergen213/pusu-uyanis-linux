# Diffuse light transport

Use `lighting_preset=quality` with `ray_gi=1`. `ray_gi_second_bounce=0` limits paths to the first secondary surface; enabled, Quality continues up to two hits, Ultra three and Reference eight. `rt_samples` controls primary hemisphere samples per receiver (1–16). Use `rt_debug=8` to see indirect diffuse before its mix with the bake; `11` shows ambient/contact visibility and `13` shows sky encountered by rays, not the sky background. See [validation](LIGHTING_VALIDATION.md).

## What changes behind a corner

A cosine-weighted ray starts on the visible side of the receiving triangle. A committed hit supplies the current interpolated UVs, material passes, paint, lightmap and geometric normal. Direct lighting is evaluated **at the hit**, with another visibility segment to each source. A red wall therefore returns different light from a blue wall, even if the receiving floor and its lightmap are unchanged. Each diffuse continuation multiplies throughput by paint, the nonmetal fraction and the fraction not reflected by Fresnel. Cosine cancels against the sampling density. The reference also selects glossy continuations, compensates for selection probability and uses Russian roulette after the third hit. See [transport.glsl](../src/shaders/vulkan/transport.glsl).

Radiance from a luminous material is proportional to its linear paint and emission scale. Diffuse rays do not add that emission again when the same quad is in the explicit emitter list. Unregistered emitters can still be hit. The original shaded texture product is returned only at the path endpoint, not at each bounce. An escaping ray sees a horizon-to-zenith approximation only in levels with a sky. This is not texture-matched environment lighting. AO radius does not truncate a GI ray. Occlusion uses distance to its first hit and attenuates only the residual bake. With GI disabled AO uses a bounded visibility segment instead.

## Limits of legacy lighting

The original assets do not provide a direct/indirect split. On supported opaque passes the renderer replaces 22% of the baked solution with the estimated diffuse return; it does not add another complete baked solution. This is an artistic calibration, not measured irradiance. A wall can block the new source but cannot remove light already painted into an asset. Unlit surfaces, incomplete geometry, two-sided thin sheets and authored overlays need separate inspection. Replacing more of the bake without a per-level source inventory can darken an entire room. Reference uses the same hybrid boundary condition; convergence cannot prove the calibration correct.

## Visibility and reconstruction

Ray origins are offset along the geometric normal. Alpha-tested hits use pass coverage; unsupported geometry is not an invisible light blocker. Unlike probe interpolation, no radiance is shared through a three-dimensional cell. Spatial and temporal taps require the same world geometry ID, similar depth and a compatible normal. Moving and animated receivers cannot lend stale history. The joint receiver packs irradiance with a finite range and is not the right path for measuring high luminance. Disable both filters for calibrated comparisons. See [denoising](DENOISING.md), [admission](RENDERING_AUDIT.md) and [known issues](RENDERING_KNOWN_ISSUES.md).
