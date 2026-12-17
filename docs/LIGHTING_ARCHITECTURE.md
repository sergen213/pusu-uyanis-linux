# Lighting architecture

Vulkan ray tracing with `rt_quality` above zero uses a physical material shader on eligible base passes. Rasterization still supplies the first visible surface. The shader evaluates direct lighting there and at secondary ray hits, using the same scene geometry and alpha coverage to test visibility. `ray_shadows` controls those visibility queries. The renderer keeps baked lighting as a source of scene information: a final indirect hit can include the authored shading. This is not a reconstruction of the original offline lights. OpenGL and legacy RT do not read the local light file.

## Design: making ray tracing visible over the baked lighting

Status: decided in December 2026 after reading the retail data and the original executable; the implementation follows this section. Until it lands, the rest of this page describes the current behaviour.

### Why ray tracing was invisible

- The launcher's "Ray-Traced" preset and the in-game menu never set `rt_quality`, so players only ever got the legacy path (traced cube replacement and a faint contact patch). The physical pipeline was reachable only by editing the settings file.
- The physical pipeline keeps the full bake and adds almost nothing on top: no dynamic object casts a shadow, traced bounce replaces a fixed 22% of the bake and is clamped, direct light exists only for an opt-in sun and for panel emitters that most levels do not have (chapter 2 has none).

### What the retail data really holds

- **No lights and no entities.** A `.pl` level has geometry, 128×128 lightmaps, a light grid, visibility and triggers. The light entities of the map compiler were not shipped.
- **No dynamic lights and no shadows in the original.** The executable's only lighting strings are `lightmap`, `$lightmap`, `lightgrid`, `lightingdiffuse` and `identitylighting`. Muzzle flashes and explosions are sprites (`sys_gun_light` uses the `particle_light_01` shader).
- **The light grid is the best light record.** Every cell (16 or 32 units) stores ambient colour, directed colour and a direction. The two direction bytes are the map compiler's convention: byte 6 is the angle from straight up, byte 7 the compass angle. The original game (`0x4073d0`, `0x408030`–`0x4080b8`) reads byte 6 as elevation instead, so it lights characters from the wrong height. The Original renderer keeps that. Ray tracing uses the true direction `(sin b6 · cos b7, sin b6 · sin b7, cos b6)`.
- **An authored sun exists in five levels.** `shd_sky_02_light` (`q3map_sun .15 .15 .1 80 0 60`) is used by `surlar_1`–`4`, `shd_sky_02_last_demo` (elevation 85) by `bitis_demosu_helikopter`. The grid confirms it: thousands of cells hold exactly that direction (bytes 21, 0) with directed colour 51, 51, 34 and ambient at 0.118 of directed. That ratio is the single-light minimum; a larger ratio means light arrives from a wider range of directions.
- **The bake has direct light and a flat ambient floor, no bounce.** In `surlar_1`, `surlar_2`, `surlar_4` and `laboratuar` about a third of all lightmap texels hold one exact grey (10, 5, 5 and 1 of 255 before the ×4 gain). Shadowed areas are that constant, with no colour from nearby lit surfaces.
- **Emitters.** `q3map_surfacelight` shaders (lamp panels, the lit window, the sky) were light sources for the bake, so their light is already in the lightmaps. Window glass is authored with an environment cube pass (`$cubemap … chrome_env2`), so the original already shows a reflection there; ray tracing swaps the cube for a traced one.

### How each effect is combined with the bake

All of this applies only to the Vulkan physical path (`rt_quality` 1–5). OpenGL, the Original preset and `rt_quality=0` are unchanged.

1. **Shadows from characters and objects.** Lightmaps hold the shadows of the level only. For a lit pixel the shader reads the grid at that point, takes the true light direction and traces toward it against moving and placed objects only (characters, props, doors; not the level). The level already shadows itself in the bake, and a ray toward an unknown indoor lamp would always end in the ceiling. A hit removes only what that light contributed: `lightmap' = floor + (lightmap − floor) × (1 − blocked × directed share)`, where `floor` is the level's flat ambient value and the directed share is `directed × N·L / (ambient above the floor + directed × N·L)` from the grid. A character's shadow is therefore exactly as dark as the building's baked shadow beside it and never black. The shadow cone widens with the grid's ambient-to-directed ratio: sharp under the sun or a single lamp, soft under open sky. In the five sun levels the authored sun direction is used directly where the grid agrees with it.
2. **Characters and props themselves.** They are lit per pixel from the same grid values, `ambient + directed × N·L × visibility`, with the true direction and the same object rays, so they shade consistently with the shadow they cast and shadow themselves and each other.
3. **Bounce light.** The bake has none, so traced bounce is new light, not a second copy. One gathered ray per pixel reads what the hit surface looks like (texture × lightmap, plus unbaked glow) and the result is filtered over neighbours and frames. The flat floor was the artists' stand-in for bounce, so the two are never added: `light = (lightmap − floor) + max(floor × ambient occlusion, bounce × lighting_bounce)`. Shade next to a sunlit wall picks up that wall's colour; a sealed dark room keeps the authored floor. Sky is not gathered for lightmapped surfaces because sky light is already baked as direct light.
4. **Glow.** Surfaces that the bake used as lights (`q3map_surfacelight`) add nothing at a gathered hit beyond their visible brightness. Bright unbaked surfaces (screens, fire, lit signs) do, which is how they start to light their surroundings.
5. **New lights.** Muzzle flashes, explosions and fire become short-lived point lights taken from the authored light sprites. They are not in the bake, so they are simply added, with traced shadows from everything.
6. **Reflections.** Unchanged in principle. Glass must keep the traced replacement of its authored cube pass on the physical path as it has on the legacy path. Rays that leave the level should see the level's own sky instead of a grey gradient.

Not done on purpose: replacing the baked sun shadows of the level with traced ones. There is no sun-free lightmap to add a sharp shadow to, and a traced edge beside a blurred baked edge would show both. Static lamps are not rebuilt as real-time lights either; their positions were not shipped and their light is already in the bake and the grid.

### Reaching it

The launcher's "Ray-Traced" preset and the in-game ray tracing switch select the physical pipeline (`lighting_preset=balanced`) instead of the legacy path. New switches, all on in that preset: `ray_caster_shadows`, `ray_dynamic_lights`, and `lighting_bounce` (0–2, default 1) for the strength of bounce light.

### How it will be checked

Same-pose captures of chapter 2 (sun level), an interior level and a firefight, with each switch on and off; a debug view of the grid direction and directed share; traced sun visibility compared with lightmap brightness to confirm the direction convention on a whole level; frame times at 3840×2160 with `tools/lighting_stats.py`.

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
