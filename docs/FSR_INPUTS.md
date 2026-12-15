# FSR input buffers on Vulkan

The input pass reuses the prepared world and actor geometry, culling, depth tests and material alpha coverage. It excludes the HUD. See [the pass](../src/renderer_vulkan_fsr_inputs.hpp), [draw selection](../src/renderer_vulkan_raster.cpp) and [vertex](../src/shaders/vulkan/material.vert) and [fragment](../src/shaders/vulkan/material.frag) variants built with `PUSU_FSR_INPUTS`.

| Single-sample attachment | Meaning |
| --- | --- |
| RG16 float | Previous UV minus current UV, Y down. Both projections exclude jitter. The SDK scales this displacement by render dimensions. |
| D32 float | Non-inverted device depth. The projection uses an effectively infinite far plane. |
| R8 normalized | Reactive weight. MAX blending preserves the strongest contribution of overlapping translucent layers. Translucency leaves the underlying opaque velocity intact. |

The jitter in render pixels shifts the color and guide projections together. The negative viewport height reverses the sign of clip-space Y. Camera cuts and discontinuities invalidate previous poses. Each matching model part uses its lighting ID, geometry, topology and vertex count to retrieve its previous world-space vertices after deformation. The previous positions are uploaded into the current frame slot. Interpolated presents do not advance pose history.

Unmatched moving objects, transient particles and unsupported sky or camera-dependent geometry use zero velocity and high reactivity. The mask values (0.9 for invalid history, 0.8 for changing materials, alpha clamped to 0.1–0.9 for ordinary translucency) are reconstruction heuristics. These weights still need visual evaluation on other scenes. Thin edges can differ from multisampled color coverage. The extra geometry pass and CPU pose copy have a cost that has yet to be profiled.

## Local GPU checks

The comparison follows IKV's Vulkan upscaler and reactive particle handling and Toyota's separate previous and current projections. Pusu uses its own per-part pose history and BDA uploads. No sibling files were modified.

The private diagnostic uses the [probe builder](../checks/ray_ao.py) and redirects the diagnostic readback in a private copy of the renderer to each input attachment. It starts retail Harabe via chapter selection in a private Gamescope display, freezes the scene at frame 120 and renders six views. This checks guide generation and SDK dispatch, without establishing campaign progression, original visual parity or performance. The [output test](../checks/fsr.py) checks the reconstructed images separately.

On the RX 7900 XTX with Mesa RADV, 1024×768 output at 67% used 686×515 inputs. The checked raster runs used different SDK jitter offsets for every capture. Direction counts below ignore absolute components up to 0.05 render pixels.

| Frozen scene change | Observed |
| --- | --- |
| Repeat with different jitter | Maximum absolute motion component 0.00086 px |
| Move camera 2 units right | 348,986 pixels with positive X, none with significant Y |
| Move skinned objects 24 units right | 12,509 pixels with negative X |
| Return skinned objects | 12,992 pixels with positive X |
| Move camera another 56 units | History reset, zero previous pose bindings, maximum residual 0.000082 px |

All six depth buffers were finite and within [0, 1]. The cut had 90,747 reactive pixels out of 353,290. A normal frame bound previous positions for 555 instances. The quiet scene and the intentional camera reset both passed the 0.05 px residual limit.

The input probe was a local diagnostic. The [public image test](FSR.md#reproduction) checks the final images with user-supplied data and Vulkan validation.

The initial SDK build produced validation errors for an image layout and a storage write. One earlier diagnostic process also exited on SIGSEGV. A GDB rerun exited normally without a stack, so its cause remains unconfirmed. The subsequent SDK build passed raster validation with 125 upscales in each run and 0 or 122 generated frames (`sdk3` and `sdk-fg2`). Their metrics files have identical SHA-256 `ec3e2425d7f8141002751cf1cf0032af729a5ec2ab279decc756d26a5886ef7e`.

A second rebuild (base game binary SHA-256 `7e06087ab4e3077456370f62e15f8730604537e1293f2ade6550a74ebfada7db`) repeated the raster checks (`sdk4`, `sdk-fg3`) and enabled ray tracing, AO, GI, both filters and frame generation (`sdk-fg-rt`). The three runs recorded 125 upscales each and 0, 122 and 121 generated frames respectively. All passed the same validation checks. The 18 raw guide files were byte-identical across all five runs. Within each run directory, `sha256sum *.bin | sha256sum` returned `83b784aa556efa011a394cd23f91b46c5171a6801a7424b8cb30b0b86bf700e3`.
