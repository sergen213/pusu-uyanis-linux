# Launcher presets

The launcher's preset buttons fill in the settings below; every field stays editable afterwards. "Restore saved" reloads the settings file.

| Button | Backend | What it sets |
|---|---|---|
| 1 Original | OpenGL | The original look: no MSAA, no anisotropy, no bloom or HDR tone mapping, no ray tracing. |
| 2 Enhanced | Vulkan (OpenGL fallback) | MSAA up to 4x, full anisotropy, bloom and HDR tone mapping where the backend has them, no ray tracing. |
| 3 Ray-Traced | Vulkan with ray queries | Enhanced filtering plus the **Balanced** lighting quality: `rt_quality=2`, MSAA off, 67% render scale with temporal upscaling (or FSR when ticked), 2 samples, and every ray effect the device supports. |

## Ray-Traced and Lighting quality

Ray-Traced selects the physical lighting path ([lighting architecture](LIGHTING_ARCHITECTURE.md)). What the player sees over the raster image:

- characters, props and doors cast shadows from the lamps recovered from the bake and from the light grid's direction (the sun outdoors), never black;
- muzzle flashes, explosions and fire light their surroundings with shadows;
- bounce light replaces the flat ambient floor of the bake, so shade beside a sunlit wall takes its colour;
- occlusion darkens contact areas, only where the bake did not already do it;
- window glass mirrors the street at grazing angles, glossy floors and metal show traced reflections.

The Lighting quality list sets the tier directly: Off returns to the legacy ray path with the same effect switches, then Performance, Balanced, Quality and Ultra (`rt_quality` 1-4; render scale 50/67/83/100%, samples 1/2/4/8). Quality and Ultra add a second bounce and atmospheric scattering. Measured costs are in [GPU performance](GPU_PERFORMANCE.md#visible-ray-tracing-over-the-bake).

Effect switches without a preset row of their own: `ray_caster_shadows` (object shadows), `ray_dynamic_lights` (effect lights), `ray_area_lights` (recovered lamps), `lighting_bounce` (bounce strength, 0-2, default 1).

`checks/launcher_presets.py` drives the real launcher and verifies that Original, Enhanced and Restore save what they show and that Ray-Traced is offered on a capable device.
