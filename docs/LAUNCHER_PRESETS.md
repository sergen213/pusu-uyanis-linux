# Launcher presets

The launcher looks like the game's own settings screen. The page list on the left (Presets, Display, Image, Lighting, Gameplay, Audio, Updates) is set in the game's menu font over its arched menu hall, and the red arrow marks the page you're on. **Save settings** and **Play Pusu** stay at the bottom of every page.

The **Presets** page has a card for each preset, with a scene from the game. Pressing a card fills in the settings below. Every field stays editable afterwards on its page. "Restore saved" reloads the settings file.

Keyboard: Tab moves through the page list, the page and the bottom buttons. Ctrl+Page Up and Ctrl+Page Down switch pages. The Alt shortcuts (for example Alt+1 for Original, Alt+R for Renderer) still work from any page: the launcher opens the right page first.

The menu hall, fonts and scenes are read from your imported game data at start-up. They are not shipped with the launcher. If they are missing, the launcher uses the packaged installer picture and ordinary fonts, and the cards appear without scenes. If the restored Enhanced UI pack is installed, its sharper menu picture, logo and fonts are used.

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
