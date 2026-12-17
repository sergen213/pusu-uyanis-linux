# Ragdoll bodies

Dead enemies fall as physical bodies once their dying animation has finished. This is a native addition. The original game has no ragdolls. The launcher option "Ragdoll bodies" (`ragdolls` in the settings file, on by default) turns it off, and the "1 Original" preset does so too.

## What the player gets

- A body that ends its dying animation over stairs, a ledge or a steep slope drops onto the real ground and slides or tumbles until it lies still. On flat ground it settles within about a second, a few units from where the animation left it.
- Knees and elbows bend one way only. Hips, shoulders, spine, neck, wrists and ankles keep human limits.
- Bullets push a body they pass through. Explosions throw bodies inside their radius. A body that has come to rest wakes up again when hit.
- Parts of the final animation frame that would lie inside a step or a curb are lifted clear, so limbs no longer vanish into raised ground.
- With the option off the game draws the original frozen pose.

## What the original does

Static reading of the patched executable (004164d0, 00414fa0 at 00415337–004154d4, 004179f0, 00423caa, 00448120 at 0044830d). No Windows runtime trace.

The original has no ragdoll and no settle or slide step. Death starts one of twelve leg and torso dying clips, lasting 2.4 to 5.7 seconds. Five milliseconds before the leg clip ends the game pauses it and sets combat state 5. From the next draw the skeleton is no longer sampled, so the body stays frozen in the last dying frame for the rest of the level. That frame puts the pelvis about 43 units below and up to 125 units beside the standing position. It is authored for flat ground, which is why a body can hang over stairs or a ledge.

The standing hull remains the only physical part. The actor tick never reads the dead state, so the hull still gets gravity at the place of death and the frozen body is drawn relative to it. Other actors and bullets pass through a corpse. Death clears mask 0x600 on the root shader and scene traces skip the hit boxes of a dying or dead actor.

Nothing reads the body's position afterwards. The dropped weapon and first-aid kit are placed at the hull position at the moment of death. The 67 `bot_*_on_dead` scripts set story counters, enable other bots, change sound volume and show, hide or re-skin named objects. In the 30 level scripts `get_bot` and `entity_delete` never appear and `entity_get_pos_x/y` is only used on the player.

## How it works

The ragdoll is visual only. The actor, its position, its animated bones and everything written to a save stay exactly as without ragdolls. Scripts, triggers, pickups, AI and saves cannot see it. The renderers receive a second set of bones for the corpse, so OpenGL, Vulkan raster and the ray-traced shadows and reflections all draw the same body.

- **Physics library.** [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.3.0 (MIT), linked statically into `pusu-game` only. It is built for baseline x86-64 without SSE4, AVX or FMA, single precision, with its cross-platform deterministic mode. All of it stays inside `src/ragdoll.cpp`.
- **Level collision.** The brushes the character mover stands on (leaf brushes whose shader has trace mask 0x200) become convex hulls. They are built on a worker thread while the level loads. The three levels measured have 3,100 to 5,900 hulls and take 12 to 33 ms. Solid hulls push a limb out of a wall or floor instead of letting it fall through.
- **Open volumes.** The game's sweeps are only stopped on the way into a brush. Some maps wrap whole rooms in a brush with a solid shader, and everything in the room moves freely inside it. A hull that contains the place where an actor stood is treated as open space.
- **Props and doors.** Visible simple objects with trace mask 0x200 are boxes that follow their object, as the mover sees them. A prop the body already lies inside at the hand-off stays passable for that body.
- **Body.** Sixteen parts per character: pelvis, spine, chest, head, upper arms, forearms, hands, thighs, shins and feet. Limbs are capsules and the rest are rounded boxes. Sizes come from that model's own skinned vertices and the joint axes from its own standing pose (`leg/still` with `common/motionless`), so thin, built and fat enemies get different bodies. Mass follows the body's volume, between 55 and 115 kg.
- **Hand-off.** When the dying clip reaches its end (combat state 5) each part starts at its exact animated place with the speed it had over the last 50 ms of the clip. Joint limits are widened to hold the pose the clip ended in, so nothing snaps.
- **Rest.** A body sleeps when it stops moving and then costs no simulation. At most 8 bodies simulate at once and the oldest is put to rest first. A body that has not settled after 12 seconds is put to rest. At most 40 bodies stay in the simulation; older ones keep their pose but no longer react to hits.
- **Timing.** The simulation runs in fixed steps of 1/60 s on the game clock and the drawn pose is blended between steps. It behaves the same at 60 and 240 frames per second and with frame generation.
- **Saves.** Ragdoll state is not saved and the save format is unchanged. After loading, every corpse falls again from its final dying pose and is simulated to rest before the first frame. The same save always shows the same bodies. They can lie a little differently from when the game was saved.
- **Scripts.** A script that hides an actor hides its ragdoll. A script that moves, rotates, animates or deletes a dead actor gets the original frozen body back.

## Limits

- The player's own death keeps the original camera sequence and animation.
- The player and living enemies walk through bodies, as in the original.
- Props are simple boxes. A body can rest on an invisible box corner of a round or hollow object.
- A final pose buried more than 48 units deep in the ground is not lifted. The solver pushes it out sideways instead.

## Checks

`ctest -R ragdoll` runs `checks/ragdoll.cpp` without game data or a GPU, on a synthetic character and synthetic levels. It checks that:

- the first drawn pose equals the animated pose;
- a standing body collapses, keeps its bone lengths, stays above the floor and falls asleep;
- knees and elbows never bend the wrong way;
- a body lying on flat ground moves less than 14 units and one hovering over a 31 degree flight of stairs comes down onto it;
- a body on a 50 degree slope slides to the bottom;
- a sleeping world does no simulation steps;
- a shot and a blast wake and move a body, and a shot that the world stops first does not;
- props hold a body and release it when removed;
- a room-sized solid brush around the body does not squeeze it;
- at most 8 bodies are awake;
- 60 and 240 updates per second give bit-identical poses, and so do two loads of the same state.

`build/bin/check_interface "$ASSET_ROOT"` adds a run on imported data. In chapters 2, 4 and 9 it kills three characters each, with ragdolls on and off, and requires that:

- the clock, random stream, every entity, every animated bone and every actor are byte-identical with and without ragdolls;
- each corpse becomes a ragdoll, the renderers receive its bones, and it comes to rest;
- no joint ends up more than 6 units inside the floor;
- loading the resulting save twice gives the same bodies, and loading it with ragdolls off draws the animated bones.

Set `PUSU_RAGDOLL_LOG=1` to print the level build time and each body's start and rest to standard error.
