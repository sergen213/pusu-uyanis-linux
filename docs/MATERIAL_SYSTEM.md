# Physical material calibration

Set `PUSU_MATERIALS` to a local text file before launching the physical Vulkan renderer. Restart after edits so already cached surfaces pick up the new values. No original assets need to change.

```text
# shader name                               roughness  metalness  IOR   emission
textures/3te_metal/shd_thin_clean_metal_02   0.31       0.95       1.50  0
textures/3te_light/shd_light_window_01       0.40       0          1.52  0.8
```

Use the **shader name**, not the texture it samples or its impact material. For an implicit shader, use the requested texture name. Matching follows the shader registry: ASCII case is ignored, but `/` and `\` are different. An override affects every instance of that shader. Supply all four numbers separated by whitespace, using decimal points. `#` starts a comment. The last valid match wins; missing, non-finite, out-of-range or extra fields invalidate that row. Unreadable files and files larger than 1 MiB are ignored. The file is read on material admission, not per draw. Unset the variable to restore the built-in interpretation.

- **Roughness** (0.04–1): perceptual width of the glossy response, from polished to matte.
- **Metalness** (0–1): fraction of exposed conductor. Paint is a dielectric even over steel.
- **IOR** (1–2.5): index of refraction for dielectric Fresnel response. It does not turn an opaque shader into transparent glass or add refraction geometry.
- **Emission** (0–16): multiplier of linear surface color, not lumens or a bloom control. Zero removes the added emission, not brightness already painted or baked into the level. An override does not by itself create a sampled area light.

## How the defaults are chosen

These are estimates, not measured material scans. `src/physical_material.hpp` reads only the shader name, the original shader's `material` label and its `q3map_surfacelight`. The label describes how a surface sounds and breaks when hit, so it is a hint, not the truth: a rusty plate, a painted container and a car window are all labelled as metal. Where the shader name says more than the label, the name wins. The legacy `reflection` command controls particle restitution and never determines optical reflectance.

Traced reflections are strongest below roughness 0.35 and fade out by about 0.8. A surface below 0.6 shows a reflection; a surface at 0.74 or above is matte.

- **Glass:** panes in `3te_glass` and the glass parts of vehicles and lamps (object shaders with `glass` in the name or ending in `_cam`, Turkish for glass) use 0.08 roughness and IOR 1.52. Framed windows, `3te_window/shd_window_*`, use 0.14 because the frame and curtains are painted into the same image. Other shaders labelled `mat_glass_01` use 0.16. Glass stays glass even when a pass borrows a metal image.
- **Water and wet surfaces:** liquid shaders in `3te_liquid` use 0.12 and IOR 1.333. Wet ground `3te_ground/shd_wet_ground_*` uses 0.24, wet stains `3te_detail/shd_wet_*` 0.22 and the wet tile floor 0.2, all with the IOR of water. The cave wall `shd_cave_wall_*` was drawn with a slowly running sheen in the original, so it is treated as damp rock at 0.4. Grass shares the `mat_wet_ground_01` label and the moss floor shares `mat_water_01`; both stay rough.
- **Tiles and polished floors:** floor tiles `3te_floor_tiled/shd_tiled_floor_*` use 0.28, clean glazed wall tiles in `3te_wall_faience` 0.2, the dirty ones 0.34 and other shaders labelled `mat_faience_wall_01` 0.32. Polished parquet `shd_polished_wood_*` uses 0.3. The paving stones and the tiled carpet in the same folder stay matte.
- **Bare metal:** plain sheet starts at 0.32 roughness and 0.95 metalness. Within the metal folders the finish follows the folder: polished `shd_thin_shiny_metal_*` 0.25, pipes 0.26, grids and fences 0.3, riveted plates and covers 0.34, tread plate 0.38. Plain textures in those folders have no label and count as bare metal. Weapon models, `3te_objects/gun_*`, use 0.38 and 0.9.
- **Painted and rusty metal:** painted metal is not a conductor at the surface and uses 0.47 and 0. A metal shader with `painted` in its name, and the shipping containers, count as painted whatever their label says. The `3te_metal_rusty` family and any metal shader with `rust` in its name use 0.84 and 0.05: the oxidized surface covers most of the conductor.
- **Masonry:** concrete, exposed brick, stone, plaster over brick and asphalt use roughness 0.86, 0.83, 0.74, 0.91 and 0.94 respectively. Castle stone and brick share a texture directory, so a reliable authored label takes precedence over the folder. Implicit textures in mixed packs use names such as `cement_asphalt` and `cement_stucco`.
- **Other solids:** raw and coated wood use 0.68 and 0.49 roughness; fabric and carpet 0.96 and plastic 0.42. Dry ground, plants and every surface that none of these rules recognise remain matte dielectrics (0.76, IOR 1.5).

Emission marks surfaces that glow by themselves. Visible image emitters use `q3map_surfacelight / 50`, capped at 16. The emitting window `shd_light_window_01` has the value 50 and defines the unit reference, 1. The invisible compiler lights, including `shd_area_light_01` with value 500, have no drawable passes; neither they nor sky surfaces receive local emission.

Shaders without `q3map_surfacelight` emit only when they are on an explicit list of faces that the original draws at full brightness without a lightmap. Nothing on the list exceeds the unit reference:

- **Lit lamp faces use 1:** the street, fluorescent and red lights in `3te_light`, the floor fluorescents of the white room, and the bulbs and covers of the lamp objects (`obj_covered_light_*`, `obj_capped_light_*`, `obj_alarm_light_01_glass`, `obj_florescent_glass`, `obj_light_13_bulb`, `obj_operation_light_glass_01`, `obj_street_light_05_cam`).
- **Screens use 0.5:** the computer monitors and laptop, the control panel screens `ctrl_panel_screen_*`, the `dm_machine_v2_tv_glass_*` screens, the television with its static, and the animated white room screen `shd_plasma_2`.

An unlit variant often differs only by a suffix, and the streetlight's off variant even samples the same image as its lit counterpart, so names are matched exactly and texture brightness alone is not evidence of emission. Ordinary lightmapped windows do not emit. Glow sprites, light shafts, muzzle flashes and flame sprites are additive effects, not surfaces, and are left alone. Screens that play a video file or begin with a mirror-like pass are not on the list either.

The four scalar parameters do not replace the original base textures, alpha tests, blending, lightmap passes or geometry normals. No normals are fabricated from color contrast. The retail `ikn_koseliS_tiled_bump` filename alone does not establish a tangent-space normal convention or a binding to a surface. Original paint can still contain baked shading; the scalar overrides cannot separate that from albedo.
