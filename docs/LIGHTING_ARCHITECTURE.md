# Lighting architecture

Vulkan ray tracing with `rt_quality` above zero uses a physical material shader on eligible base passes. Rasterization still supplies the first visible surface. The shader evaluates direct lighting there and at secondary ray hits, using the same scene geometry and alpha coverage to test visibility. `ray_shadows` controls those visibility queries. The renderer keeps baked lighting as a source of scene information: a final indirect hit can include the authored shading. This is not a reconstruction of the original offline lights. OpenGL and legacy RT do not read the local light file.

## What ray tracing adds over the baked lighting

Pick **Işın izlemeli** in AYARLAR › GELİŞMİŞ › Hazır. That preset selects the physical pipeline at the Balanced tier; **Lighting quality** offers Performance, Balanced, Quality and Ultra. OpenGL, the Original preset and `rt_quality=0` render as before.

### What the retail data holds

- **No lights and no entities.** A `.pl` level has geometry, 128×128 lightmaps, a light grid, visibility and triggers. The original has no dynamic lights and no shadows: its only lighting strings are `lightmap`, `$lightmap`, `lightgrid`, `lightingdiffuse` and `identitylighting`.
- **The light grid is the light record.** Every cell (16 or 32 units) stores ambient colour, directed colour and a direction. The direction bytes follow the map compiler: byte 6 is the angle from straight up, byte 7 the compass angle, and cell (0,0,0) sits at `ceil(minimum / spacing) × spacing`. The original game reads byte 6 as an elevation (`0x408030`–`0x4080b8`) and uses a shifted origin, so it lights characters from the wrong direction. The Original renderer keeps that. Ray tracing uses the compiler's reading, under which lamp objects line up with the stored directions (in `surlar_4` 89% of the directed light around a lamp points at it, against 13% with the game's origin).
- **An authored sun exists in five levels** (`surlar_1`–`4`, `bitis_demosu_helikopter`). It shows as thousands of grid cells with one identical direction and the single-light ambient ratio of 0.118.
- **Lamps are objects.** Fixtures such as `obj_covered_light_03` are placed by the level's object list. Where a baked light stands, the surrounding grid cells point at it; that test also gives its brightness (directed light × squared distance) and colour. Decorative or switched-off fixtures and the fire barrels fail it.
- **Some levels have a flat ambient floor and no bounce.** In `surlar_1`, `surlar_2`, `surlar_4` and `laboratuar` about a third of all lightmap texels hold one exact grey. The other levels vary everywhere, which is what a bake with soft light of its own looks like.

### How each effect is combined with the bake

1. **Shadows from characters and objects** (`ray_caster_shadows`). Lightmaps hold the shadows of the level only; props and characters are not in them. For a lit pixel the shader works out which lights put the light there: the recovered lamps in range, and for the remainder the grid's own direction (the sun where one exists). It traces toward each against characters and props only, held in their own small acceleration structure, and removes just that light's share: `lightmap' = floor + (lightmap − floor) × surviving share`. A shadow is therefore as dark as the level's own baked shadow beside it and never black. A lamp behind a wall is checked against the level first and takes nothing away. Edges soften with the lamp's size and with how wide the grid says the light is: sharp under the sun, soft under open sky.
2. **Characters and props** are lit per pixel from the same sources: grid ambient, recovered lamps with rays against everything, and the grid's direction for what the lamps do not explain. Lamps never add more than the grid recorded at that point. Lamp and grid visibility for objects is the fraction of four fixed ring probes that see the light, so soft shadows of other objects fall on them without dotted edges.
3. **Lamps** (`ray_area_lights`). Up to 40 of the level's recovered lamps nearest the camera are listed each frame. Besides shadows they leave a highlight on glossy floors. They add no diffuse light to the level: that is already in the bake.
4. **Effect lights** (`ray_dynamic_lights`). Muzzle flashes, explosions, sparks and fire are authored as glow sprites (`particle_light_01`, `particle_fire_01`, …). While such a sprite is alive it is also a point light, shadowed by everything. This light is new, so it is simply added.
5. **Bounce light** (`ray_gi`, strength `lighting_bounce`). In a level with a flat floor the floor was the stand-in for bounce, so the two are never added: `light = (lightmap − floor) + max(floor × occlusion, bounce)`. Traced bounce already returns what each blocked ray hit, so occlusion only darkens the flat floor. In a level without one, bounce shows only where it exceeds everything the bake put there. A gathered ray that lands on a lamp face returns nothing, because that is the lamp's direct light, and sky is not gathered because sky light is baked as direct light. With a second bounce (Quality and up) every hit returns its own bake and each further hit takes back the flat floor it replaces, so a shaded wall keeps the light of the sunlit floor it faces. The estimate is accumulated over frames while time passes; a repeated frame with the same simulation time and camera (pause, same-pose captures) keeps its stored estimate exactly.
6. **Ambient occlusion** (`ray_ao`) darkens only the flat ambient floor, never the bounce that replaced it and never a traced shadow. In levels without a flat floor it acts on a fixed 30% of the lightmap, and only characters and props occlude there: that bake already darkened the level's own corners and wall feet, and occluding them again drew dark bands.
7. **Reflections** (`ray_reflections`). Window glass replaces its authored cube image with the traced mirror image only in its Fresnel share (`cube × (1 − F) + traced × F`), on the physical and on the legacy path; mirrors, metal and water reflect fully. Lit surfaces add a traced reflection weighted by their own Fresnel term. With one reflection ray per pixel, roughness widens the ray's footprint so rougher surfaces read their reflection from a blurrier texture level. Roughness and IOR come from the [material table](MATERIAL_SYSTEM.md).
8. **Smooth normals.** Lighting and rays use interpolated vertex normals at the pixel and at every ray hit; rays still start off the real face. Flat level faces that meet at less than 55° on the same shader (round pillars, pipes made of brush faces) get averaged normals at load. Wall corners, steps and box edges stay sharp. Shaders that read normals in the original renderer (environment or cube coordinates, deforms) and lamp faces are left alone, so raster output does not change. Shadow rays from a smooth-shaded object start slightly toward the smooth normal, at most 1.5 units, so low-poly curves get no jagged terminator.

Not done on purpose: replacing the level's baked sun shadows with traced ones. There is no sun-free lightmap to add a sharp shadow to, and a traced edge beside a blurred baked edge would show both.

### Checking it

`checks/rt_visible.py` walks from a chapter start, optionally fires, freezes the scene and renders it once per switch, so each effect's contribution is the difference between two images of one pose. It also prints what was recovered (lamps, sun, floor). Run it on a private display:

```sh
python3 checks/rt_visible.py --build build --data .work/native-import --out NEW_DIR --chapter 2 --pitch 160
python3 checks/rt_visible.py --build build --data .work/native-import --out NEW_DIR --chapter 2 --fire --walk 30
python3 checks/rt_visible.py --build build --data .work/native-import --out NEW_DIR --chapter 9 --walk 30 --validate
```

## Trying it

Start with a **fresh** `--settings` file containing `renderer=vulkan` and `lighting_preset=performance` on separate lines. Presets set defaults; explicit fields win regardless of line order. Saving expands those defaults into individual settings. Changing just the preset in an expanded file can leave its old values active.

`original` disables RT. `performance`, `balanced`, `quality`, `ultra`, `reference` select `rt_quality` 1–5, scale 50/67/83/100/100 percent and `rt_samples` 1/2/4/8/1 respectively. Zero quality with rays on uses legacy RT. Quality and Ultra add GI continuation and atmospheric scattering; Reference is for [accumulated captures](PATH_TRACING_REFERENCE.md). `rt_max_height=720` caps a scaled physical world without shrinking UI; zero, native scale and FSR bypass it. Directional light is opt-in (`virtual_light_enabled=1`, `sun_angle` in degrees). Adjust `rt_radius`, `sky_strength`, `exposure_ev`, `auto_exposure` and `adaptation_speed` independently.

Launch with `PUSU_LIGHTING_KEYS=1` on a physical profile for temporary overrides. F1 cycles debug views. F2–F6 toggle sun, shadows, AO, GI and GI continuation. F7–F11 toggle reflections, local lights, GI filtering, volume and metering. F12 restores the profile. The switches do not write settings. A source, suitable receiver and enabled parent effect are still required.

`rt_debug` views: 0 composite; 1–6 base, normal, roughness, metalness, depth, camera motion; 7–13 direct, indirect diffuse, specular, visibility, AO, emission, traced sky; 14–15 per-fragment rays / 24 and alpha candidates / 32 (not hardware traversal counts); 16–19 confidence, spatial AO variance, disocclusion and luminance; 20 log RGB; 21 exposure. Unsupported passes and interface elements can retain their normal colors.

## Sources and calibration

- The virtual directional light is separate from local lamps. On axis its incident irradiance is `π × virtual_light_strength × light_color` in linear scene units. Increasing the angular diameter spreads the shadow boundary, not the total axial irradiance.
- `ray_area_lights` enables the lamps recovered from the level (above) and the optional light file below. Only the legacy path (`rt_quality=0`) still extracts lit four-vertex panels and adds their light; on the physical path that would light a room twice.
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

Malformed rows are skipped with file and line diagnostics. Selectors are resolved on level changes. Eight slots are available for file lights; excess rows are ignored. Recovered lamps and effect lights have their own list. The list is not sorted by camera distance, so moving the camera cannot swap emitters in or out.
