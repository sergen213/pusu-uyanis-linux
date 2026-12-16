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

These are estimates, not measured material scans. `src/physical_material.hpp` uses the original shader's `material` label as a hint, with specific exceptions for misleading collision and sound labels. The legacy `reflection` command controls particle restitution and never determines optical reflectance.

- **Masonry:** concrete, exposed brick, stone, plaster over brick and asphalt use roughness 0.86, 0.83, 0.74, 0.91 and 0.94 respectively. Castle stone and brick share a texture directory, so a reliable authored label takes precedence over the folder. Implicit textures in mixed packs use names such as `cement_asphalt` and `cement_stucco`.
- **Metal:** clean metal starts at 0.36 roughness and 0.95 metalness. Painted metal uses 0.47 and 0. The `3te_metal_rusty` family uses 0.84 and 0.05 despite its clean-metal impact label. The oxidized surface covers most of the conductor.
- **Other solids:** raw and coated wood use 0.68 and 0.49 roughness; fabric and carpet 0.96, plastic 0.42 and glazed tile 0.32. Unknown surfaces remain matte dielectrics (0.76, IOR 1.5).
- **Glass and water:** glass uses 0.16 roughness and IOR 1.52 even when a pass borrows a metal image. Liquid shaders use 0.12 and 1.333. The moss floor also carries `mat_water_01` but stays rough; wet tile retains a broader highlight than open water.

Visible image emitters use `q3map_surfacelight / 50`, capped at 16. The emitting window defines the unit reference. The invisible compiler lights, including `shd_area_light_01` with value 500, have no drawable passes; neither they nor sky surfaces receive local emission. A small explicit set of lit street, fluorescent and red light shaders uses 1, and identified display faces use 0.5. The streetlight's off variant samples the same image as its lit counterpart, so texture brightness alone is not evidence of emission.

The four scalar parameters do not replace the original base textures, alpha tests, blending, lightmap passes or geometry normals. No normals are fabricated from color contrast. The retail `ikn_koseliS_tiled_bump` filename alone does not establish a tangent-space normal convention or a binding to a surface. Original paint can still contain baked shading; the scalar overrides cannot separate that from albedo.
