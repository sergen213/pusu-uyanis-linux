# Ray-traced shadows

In Vulkan physical lighting, enable ray tracing and **ray shadows**. Enable the virtual directional light for sun shadows, or local lights for shadows from level sources. Turning shadows off bypasses direct visibility tests; it does not remove the lights. The original renderer and legacy RT path keep their existing lighting.

## Shadows from characters and objects

On the physical path `ray_caster_shadows` (on in the Ray-Traced preset) lets the player, enemies, corpses, doors and props shadow the baked level and each other, with no light file and no virtual sun. The light they block is the light the bake recorded: lamps recovered from the level, and otherwise the direction stored in the light grid (the authored sun outdoors). A blocked light loses only its own share of the lightmap, so these shadows match the depth of the level's baked shadows and never turn black. Several lamps give several shadows. Four fixed probes on a ring over the light (two for weaker lamps, the outermost spiral points for the grid direction) find the shadow the same way in neighbouring pixels; a rotated golden-angle spiral refines it only where a probe is blocked, so edges soften with the lamp's size and with distance from the object without lit dots inside them. Characters and props shaded with smooth normals start their shadow rays up to 1.5 units toward the smooth normal, so low-poly curves get no jagged terminator. A lamp's highlight on a glossy floor is only drawn if the level does not hide the lamp. `rt_debug=10` shows this visibility; `rt_debug=22` shows which light an object shadow removed (red: lamps, green: grid direction, blue: strongest lamp blocked). See [lighting architecture](LIGHTING_ARCHITECTURE.md).

Muzzle flashes, explosions and fire (`ray_dynamic_lights`) are point lights for as long as their sprite lives and are shadowed by everything.

## Reading the shadow view

Shadow visibility is the fraction of incident direct light that reaches a receiver. Samples are weighted by linear luminance, source geometry and the receiving cosine, **before** material response. White means no occlusion or no contributing source; black means all contributing samples were blocked. A partially blocked bright lamp counts more than a fully blocked dim one. This is not the final surface brightness: blocking direct light does not mask the bake, emission, sky or indirect light. AO and the separate character contact effect are not the shadow test.

## Source size and energy

- **Sun:** The configured angle is the full diameter in degrees. A zero diameter uses one hard ray. A finite sun samples a projected disk about the direction toward the light. Dividing by the axial cosine accounts for the projected sampling density. For a small angle and a receiver perpendicular to the sun, an occluder a distance `h` above it produces a transition about `2 h tan(diameter / 2)` wide. The sun’s linear RGB times `π × virtual_light_strength` is the unoccluded normal irradiance. This preserves the old strength scale for an ideal white Lambertian receiver, independent of disk size.
- **Panels:** The two world-space half-edge vectors span the emitting surface. Only the front emits. Uniform area samples contribute `radiance × area × emitter cosine / distance²` before receiver cosine. For a nearby orthogonal panel (squared center distance below four times its area), the shader instead samples directions uniformly over its subtended solid angle and weights by that angle. This concentrates samples near the receiver without the large inverse-square spikes from sampling a nearby panel uniformly in area. Skewed panels use the area estimator.
- **Point and spot sources:** Each uses one ray. Irradiance perpendicular to the ray is `intensity / distance²` in game coordinates. Spots additionally fade from full strength at the inner cone to zero at the outer cone, interpolating in cosine space. Equal cone angles give a hard edge. Neither source has an invented physical radius, so its shadow stays sharp.

Local colors are decoded from sRGB once; the intensity or emitted radiance multiplier is linear. For example, to give a perpendicular, perfectly diffuse white surface radiance `S` at range `r`, set point intensity to `π S r²`. These are relative scene units, not measured lux or candelas. Direct shading uses the same metalness, IOR-derived Fresnel, Lambertian diffuse and roughness-dependent GGX response for primary and secondary receivers.

## Visibility and sampling

The shader evaluates the enabled sun and up to eight packed local lights. It rejects back-facing panels, out-of-cone samples and directions below the receiver before tracing. Point and spot sources and a zero-size sun are not resampled even at higher quality. Finite lights stratify samples with a fixed pixel and light offset during gameplay. Only reference mode shifts the pattern with the accumulation phase. A secondary hit gets one sample per source. There is no direct-light history or reservoir; a low sample count can leave visible stipple in penumbras, especially in motion.

All sources use the same hardware visibility query. Its offset grows with local floating-point spacing, not map size. Local rays aim from that offset toward the sampled point and stop two offsets short to avoid hitting the source itself. Sun rays span the admitted scene bounds. Candidate triangles use the renderer’s instance and primitive mapping, face rules and depth-writing alpha coverage. This lets admitted moving meshes cast shadows and lets light through holes in cutout textures. Blending alone does not model colored transmission. Geometry absent from the acceleration structure cannot cast a shadow.

## Visual checks

1. Freeze the scene and compare zero and nonzero sun diameters at fixed intensity. Check the lit side as well as the edge: broadening a shadow must not brighten an unobstructed wall.
2. Compare the same blocker touching a floor and raised above it. A finite source should produce a wider transition with separation; a point source should not.
3. Walk a character past a doorway and cutout fence. Check contact at the feet, holes in the fence, occlusion across the wall and light remaining from other sources. Compare direct lighting and visibility separately from the final image.
