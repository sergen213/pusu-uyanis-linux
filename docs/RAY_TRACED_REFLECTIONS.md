# Ray-traced reflections

Choose a physical Vulkan preset, enable the game's reflections and `ray_reflections=1`, and compare `rt_debug=9` with the same camera and `ray_reflections=0`. Use `rt_debug=3` for roughness and `4` for metalness. Do not use the raw brightness of windows to judge specular response: a window can have a baked texture, emission, an overlay and a reflection.

## From surface to hit

The opaque base pass uses the view and shading normal for reflection and the geometric face for origin offset and hemisphere rejection. It traces the level acceleration structure rather than stepping in the depth buffer. An off-camera object can contribute if its geometry was admitted. The hit is shaded with interpolated attributes, textures, direct visibility, emission and terminal baked shading. Environment and camera-dependent passes are excluded from the hit's diffuse texture evaluation to avoid sampling another camera's reflection recursively. On escape, eligible levels return sky radiance. This does not implement refraction or transport through blended glass.

## Window glass and other cube passes

Windows are an authored cube image (the pane's base pass) under a blended window texture and the lightmap. With rays on, on the physical and on the legacy path, the cube image is replaced by the traced mirror image only in its Fresnel share: `cube × (1 − F) + traced × F` in linear light, with Schlick's F from the material IOR. Head-on a pane keeps its authored look; at grazing angles it becomes a mirror of the street. Taking the traced image at full strength turned the dark recess round each pane and the curtain alpha pattern into black stripes. Metal and mirrors (`3te_effect/shd_mirror`, metalness 1) and water (IOR below 1.4) keep the full traced reflection. On the physical path every authored cube pass is traced, captured or not, and it is not lit as an albedo.

Dielectrics use the squared IOR contrast for normal-incidence reflectance. Metals tint the lobe with paint and lose diffuse response. Fresnel increases at grazing incidence. The real-time approximation fades the traced lobe between perceptual roughness 0.35 and 0.82 and attenuates the residual bake by the reflected fraction. It is possible to lose energy when a reflection has no admitted hit or sky. Keep the same lighting controls when comparing materials.

Performance and Balanced use a single reflected axis; roughness widens that ray's footprint (spread `0.004 + 0.5 r²` per unit distance) so rougher surfaces read their reflection from a blurrier texture level. Quality samples three microfacet directions, Ultra twelve. Each pixel rotates its sequence independently, but the angle does not advance on a paused view. This avoids the displaced copies of a bright card seen with a common phase; small sources can still look grainy. These paths do **not** use the diffuse temporal filter. Reference removes the gloss cutoff, samples GGX half vectors, applies correlated Smith masking and the reflected-direction PDF correction, and accumulates independent frames in the [reference tool](PATH_TRACING_REFERENCE.md).

## Reproduction

Run [the lab](../checks/lighting_lab.py) and compare `mirror`, `mirror-no-card`, `mirror-off`, `brushed`, `normal` and `grazing`. The patch is behind the camera. Removing it or disabling reflections must remove the signal, not merely change a flag. The rough patch must spread energy beyond the sharp outline and lower the peak. The constant radiance pair checks the sum of reflected and residual terms at two angles, not all material parameters or the complete multibounce model. See [validation](LIGHTING_VALIDATION.md) for measurements.
