# Lighting architecture

Vulkan ray tracing with `rt_quality` above zero uses a physical material shader on eligible base passes. Rasterization still supplies the first visible surface. The shader evaluates direct lighting there and at secondary ray hits, using the same scene geometry and alpha coverage to test visibility. `ray_shadows` controls those visibility queries. The renderer keeps baked lighting as a source of scene information: a final indirect hit can include the authored shading. This is not a reconstruction of the original offline lights. OpenGL and legacy RT do not read the local light file.

## Trying it

Start with a **fresh** `--settings` file containing `renderer=vulkan` and `lighting_preset=performance` on separate lines. Presets set defaults; explicit fields win regardless of line order. Saving expands those defaults into individual settings. Changing just the preset in an expanded file can leave its old values active.

`original` disables RT. `performance`, `balanced`, `quality`, `ultra`, `reference` select `rt_quality` 1–5, scale 50/67/83/100/100 percent and `rt_samples` 1/2/4/8/1 respectively. Zero quality with rays on uses legacy RT. Quality and Ultra add GI continuation and atmospheric scattering; Reference is for [accumulated captures](PATH_TRACING_REFERENCE.md). `rt_max_height=720` caps a scaled physical world without shrinking UI; zero, native scale and FSR bypass it. Directional light is opt-in (`virtual_light_enabled=1`, `sun_angle` in degrees). Adjust `rt_radius`, `sky_strength`, `exposure_ev`, `auto_exposure` and `adaptation_speed` independently.

Launch with `PUSU_LIGHTING_KEYS=1` on a physical profile for temporary overrides. F1 cycles debug views. F2–F6 toggle sun, shadows, AO, GI and GI continuation. F7–F11 toggle reflections, local lights, GI filtering, volume and metering. F12 restores the profile. The switches do not write settings. A source, suitable receiver and enabled parent effect are still required.

`rt_debug` views: 0 composite; 1–6 base, normal, roughness, metalness, depth, camera motion; 7–13 direct, indirect diffuse, specular, visibility, AO, emission, traced sky; 14–15 per-fragment rays / 24 and alpha candidates / 32 (not hardware traversal counts); 16–19 confidence, spatial AO variance, disocclusion and luminance; 20 log RGB; 21 exposure. Unsupported passes and interface elements can retain their normal colors.

## Sources and calibration

- The virtual directional light is separate from local lamps. On axis its incident irradiance is `π × virtual_light_strength × light_color` in linear scene units. Increasing the angular diameter spreads the shadow boundary, not the total axial irradiance.
- `ray_area_lights` enables the local light list. The renderer first extracts visible, static, prelit four-vertex emitters from level data. Invisible light compiler volumes and sky shaders do not become local lamps. Retail panel color comes from the material and its radiance scale is `min(surface_light / 50, 1)`. This is an authored scale, not a measurement in nits.
- A local point or spot contributes irradiance `I × cos(receiver angle) / distance²` before visibility and spot attenuation. For an ideal white Lambertian receiver on axis, intensity `π × S × r²` gives diffuse radiance `S` at range `r`. A rectangular lamp emits radiance `L` on its front side. Its far-field on-axis intensity approaches `L × area`; nearby surfaces see the angle subtended by the panel. Panel dimensions therefore affect both energy and shadow softness.

Positions and distances use the original level coordinates, not meters. The data provides no absolute exposure or calibrated world scale. If a project measures `u` world units per meter and chooses `e` lux per scene irradiance unit, enter `candela × u² / e` for point or on-axis spot intensity, and `cd/m² / e` for panel radiance. Use the same calibration for the whole scene. Compare at fixed exposure, not by matching the brightness of tone-mapped pixels.

## Optional local light file

Set `PUSU_LIGHTS` to a text file path **before launch**. It is read once, at first use. Restart after editing. Without it, no extra lights are placed. Use measured fixture positions, normals and sizes from the level. Do not duplicate an already extracted panel. File lights do not add visible meshes or change the original assets.

Use one space-separated row per lamp, decimal points for fractions and `#` for comments:

```text
selector point x y z kelvin I
selector spot  x y z kelvin I dx dy dz inner outer
selector rect  x y z kelvin L ux uy uz vx vy vz
```

1. Choose `shader:name` or `trigger:name` to require an exact, case-sensitive entry in the current level's shader or trigger list. The renderer has no level filename. Use a distinctive marker: shared markers match multiple levels. `*` explicitly selects every level. Names must be single tokens.
2. Enter the center `x y z`, temperature (1667–25000 K), and positive intensity or radiance. The Planckian chromaticity approximation uses 6500 K as neutral. It clips out-of-gamut negative channels and stores sRGB color plus a scale that preserves the specified **linear luminance** after decoding. Changing temperature does not change the target luminance.
3. For a spot, give a nonzero direction **from** the lamp and cone half-angles in degrees (`0 ≤ inner ≤ outer ≤ 90`, `outer > 0`). Intensity is constant inside the inner cone, fading smoothly in cosine space to zero at the outer cone. Equal angles give a hard cutoff. For a panel, U and V point from the center to the midpoints of adjacent edges. Area is `4 × |U × V|`; `U × V` points toward the lit side. Swap U and V to reverse it.
4. Optionally append `pulse Hz depth` or `move dx dy dz Hz`, or both in either order. For scene time `t` in seconds the wave is `sin(2π × Hz × t)`. Pulse multiplies intensity by `1 + depth × wave` (`0 ≤ depth ≤ 1`); movement adds the given displacement times the wave to the center. Frequencies must be positive. Both restart at the same phase for the same scene time.

For example, in a **test scene** with a `hall` trigger, this spot points downward and varies between 75% and 125% of its nominal intensity once per second:

```text
trigger:hall spot 0 0 100 3000 31415.93 0 0 -1 20 35 pulse 1 0.25
```

Malformed rows are skipped with file and line diagnostics. Selectors are resolved on level changes. Eight local slots are available in total: extracted panels take priority, then matching file rows in order. Excess rows are ignored. The list is not sorted by camera distance, so moving the camera cannot swap emitters in or out.
