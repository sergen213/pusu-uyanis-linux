# Ragdoll bodies

Dead enemies become physical bodies the moment they die. While the dying animation plays, the body follows it with its own muscles and takes every hit, and it ends as a limp body that lies on the real ground. This is a native addition. The original game has no ragdolls. The launcher option "Ragdoll bodies" (`ragdolls` in the settings file, on by default) turns it off, and the "1 Original" preset does so too.

## What the player gets

- The dying animation plays on a physical body (in the spirit of Euphoria). Its joints pull towards the animation with strong muscles at first and let go over the clip, so the body gives way and is limp well before the clip ends. On flat ground it follows the animation closely (a few units off at first, up to about 30 units by the end) and lies where the animation leaves it.
- On stairs, a ledge or a steep slope the body falls onto the real ground while it dies, instead of hanging in the air in a pose made for flat ground and dropping at the end. Nothing holds it up: the animation can steer the body sideways and turn it only while some part touches the ground, so a body never flies off a slope. It then slides or tumbles down. A body on a flight of stairs or ground steeper than about 21 degrees slides down to the bottom.
- The round that kills an enemy and every later round push the part they hit at the point they hit it, while the enemy is still dying: a head snaps back, a shot leg buckles. The hit part and the joint above it go weak for a moment, then the animation pulls them back while its strength fades. An explosion makes a dying body stagger.
- Knees and elbows bend one way only. Hips, shoulders, spine, neck, wrists and ankles keep human limits.
- Bullets push a lying body they pass through: the part that is hit jerks and the body shifts a few units per round. Explosions throw bodies inside their radius (a barrel 100 units away throws a body about 80 units). A body that has come to rest wakes up again when hit. The original impact effects and sounds play as before.
- With the option off the game draws the original frozen pose.

## What the original does

Static reading of the patched executable (004164d0, 00414fa0 at 00415337–004154d4, 004179f0, 00423caa, 00448120 at 0044830d). No Windows runtime trace.

The original has no ragdoll and no settle or slide step. Death starts one of twelve leg and torso dying clips, lasting 2.4 to 5.7 seconds. Five milliseconds before the leg clip ends the game pauses it and sets combat state 5. From the next draw the skeleton is no longer sampled, so the body stays frozen in the last dying frame for the rest of the level. That frame puts the pelvis about 43 units below and up to 125 units beside the standing position. It is authored for flat ground, which is why a body can hang over stairs or a ledge.

The standing hull remains the only physical part. The actor tick never reads the dead state, so the hull still gets gravity at the place of death and the frozen body is drawn relative to it. Other actors and bullets pass through a corpse. Death clears mask 0x600 on the root shader and scene traces skip the hit boxes of a dying or dead actor.

Nothing reads the body's position afterwards. The dropped weapon and first-aid kit are placed at the hull position at the moment of death. The 67 `bot_*_on_dead` scripts set story counters, enable other bots, change sound volume and show, hide or re-skin named objects. In the 30 level scripts `get_bot` and `entity_delete` never appear and `entity_get_pos_x/y` is only used on the player.

## How it works

The ragdoll is visual only. The actor, its position, its animated bones and everything written to a save stay exactly as without ragdolls. Scripts, triggers, pickups, AI and saves cannot see it. The renderers receive a second set of bones for the corpse, so OpenGL, Vulkan raster and the ray-traced shadows and reflections all draw the same body.

- **Physics library.** [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.3.0 (MIT), linked statically into `pusu-game` only. It is built for baseline x86-64 without SSE4, AVX or FMA, single precision, with its cross-platform deterministic mode. All of it stays inside `src/ragdoll.cpp`. Its licence is installed as `share/doc/pusu/JoltPhysics-LICENSE.txt`; the AppImage carries it with the pinned source record in `usr/share/licenses/JoltPhysics/`.
- **Level collision.** The brushes the character mover stands on (leaf brushes whose shader has trace mask 0x200) become convex hulls. They are built on a worker thread while the level loads. The three levels measured have 3,100 to 5,900 hulls and take 12 to 33 ms. Solid hulls push a limb out of a wall or floor instead of letting it fall through.
- **Open volumes.** The game's sweeps are only stopped on the way into a brush. Some maps wrap whole rooms in a brush with a solid shader, and everything in the room moves freely inside it. A brush that holds both the centre and the feet of an actor's standing hull is treated as open space. A rock or a step that the hull only cuts into stays solid, so a body lands on it instead of falling through it.
- **Props and doors.** Props are loaded into the physics world before a new body spawns, so a chair or crate it dies inside is passable for it from the start. Visible simple objects with trace mask 0x200 are boxes that follow their object, as the mover sees them. A prop the body already lies inside at the hand-off stays passable for that body.
- **Body.** Sixteen parts per character: pelvis, spine, chest, head, upper arms, forearms, hands, thighs, shins and feet. Limbs are capsules and the rest are rounded boxes. Sizes come from that model's own skinned vertices and the joint axes from its own standing pose (`leg/still` with `common/motionless`), so thin, built and fat enemies get different bodies. Mass follows the body's volume, between 55 and 115 kg.
- **Dying.** When an enemy dies (combat state 4) each part starts at its exact place in the first frame of the dying clip, so the drawn body does not change. Every 1/60 s physics step the clip is sampled at that step's game time and each joint motor is aimed at the clip's angle for that joint. The motors are springs with a torque limit per joint (320 N m at a hip, 280 at a knee, 260 in the spine, 45 at the neck, 10 at a wrist, for a 75 kg body), full strength for the first 10 % of the clip and fading smoothly to nothing at 70 %. The pelvis is pulled after the clip's pelvis sideways and turned towards its orientation with a capped push (at most half the body's weight), only while the body touches the level or a prop. Nothing pulls a body up.
- **Hit while dying.** A round gives its part an impulse at the point it enters. That part's joint drops to 10 % strength and the joint above it to about a third, recovering over 0.3 s, and the pelvis push drops to 30 %. A blast cuts all motors to 20 % and the pelvis push to zero for 0.6 s. The round that kills an enemy reaches its hit box before the body exists, so it is kept and given to the new body in the same frame.
- **End of the clip.** At combat state 5 the motors are switched off on the same bodies, so nothing moves at that moment, and joint friction takes over.
- **More than eight dying at once.** At most 8 bodies are powered at a time. An enemy that dies while eight others are dying plays the original animation and starts as a limp body at the clip's end, as in version 0.2.0: each part starts with the speed it had over the last 50 ms of the clip, joint limits are widened to hold the final pose, and a final pose partly inside the ground is simulated just high enough to be free (up to 48 units, or up to 96 while the pelvis stays at most 24 units above the centre of the standing hull) while the drawn body eases up to it. Bodies restored from a save start the same way.
- **Friction.** Body parts have friction 0.5 and the level 0.3, about 0.39 together. Stairs are often covered by an invisible ramp that the player walks on (27 degrees on the stairs in Surlar 2), so a body slides down the flight instead of sticking to it.
- **Rest.** A body sleeps when it stops moving and then costs no simulation. A dying body never sleeps. At most 8 bodies simulate at once besides the dying ones, and the oldest resting body is put to rest first. A body that has not settled after 12 seconds is put to rest. At most 40 bodies stay in the simulation; older ones keep their pose but no longer react to hits.
- **Timing.** The simulation runs in fixed steps of 1/60 s on the game clock and the drawn pose is blended between steps. It behaves the same at 60 and 240 frames per second and with frame generation.
- **Shots.** Each round gives the part it passes through an impulse of 15 + 70 × its body damage: 25 kg m/s for the M4, 40 for the CZ75 and the AK, 57 for the magnum and 50 for each shotgun pellet. Three magnum rounds move a body on flat ground about 13 units.

## Cost

Measured in Surlar 2 at 3840×2160 on a Ryzen 9 5950X and Radeon RX 7900 XTX (RADV), VSync off, wall-clock time of whole frames (update, draw and present) with eight bodies on flat ground and four on the stairs in view:

| Preset | Ragdolls | 8 bodies at rest | 8 bodies simulating | 4 bodies at rest | 4 bodies simulating |
| --- | --- | --- | --- | --- | --- |
| Enhanced (Vulkan raster) | on | 4.11 ms (p99 4.69) | 4.07 ms (p99 4.71) | 3.12 ms (p99 3.54) | 3.14 ms (p99 3.45) |
| Enhanced (Vulkan raster) | off | 4.09 ms (p99 4.97) | — | 3.12 ms (p99 3.33) | — |
| Ray-Traced | on | 55.3–58.8 ms | 56.1 ms | 44.3 ms | 45.3 ms |
| Ray-Traced | off | 53.9–55.3 ms | — | 41.7 ms | — |

One simulation step of all bodies took at most 0.83 ms. With the raster renderer the difference is within measurement noise.

A dying body costs about 0.04 ms of one CPU core per physics step (60 steps a second), clip sampling included. Measured on imported Surlar 2 and Askeri Üs 1 with `check_ragdoll_steep ... --crowd N`: one dying body 0.06 ms per step for the whole world, eight at once 0.33 to 0.41 ms on average and 0.97 ms at most, about 2.5 % of one core while all eight die.

With ray tracing, eight bodies at rest cost about 1.5 to 3 ms per frame at 4K (two alternating runs each, two sessions; identical runs differ by up to 2 ms). This is GPU ray work on the bodies themselves, not work redone every frame:

- A body at rest is not stepped, and its drawn bones, frame and culling frame stay bit-identical from frame to frame (`checks/ragdoll_view.py --timing` checks this).
- The ray-tracing acceleration structure build is 0.33 ms per frame with or without ragdolls. Its cache keeps a body's structure because the skinned vertices do not change. CPU skinning, structure preparation and upload take the same time as for frozen bodies (the renderer skins every skinned model each frame either way).
- Without ray-traced ambient occlusion and contact shadows the difference drops to about 0.75 ms (33.7 against 33.0 ms). Those short rays from the floor around a body that lies flat on it find the body. The frozen original bodies hang in the air or sink into the floor, which probably leaves less floor near them.

Building the level collision for Surlar 2 (3,096 hulls) takes 13 ms on a worker thread while the level loads.
- **Saves.** Ragdoll state is not saved and the save format is unchanged. After loading, every corpse falls again from its final dying pose and is simulated to rest before the first frame. The same save always shows the same bodies. They can lie a little differently from when the game was saved.
- **Scripts.** A script that hides an actor hides its ragdoll. A script that moves, rotates, animates or deletes a dead actor gets the original frozen body back.

## Limits

- The player's own death keeps the original camera sequence and animation.
- The player and living enemies walk through bodies, as in the original.
- Props are simple boxes. A body can rest on an invisible box corner of a round or hollow object.
- A body that dies on the very edge of a drop can fall over it with its dying animation. It falls straight down at the edge, as a body would.
- The muscles cannot fully follow an animation that walks the body into a wall or a rock: the body stops against it.
- When more than eight enemies die at once, the extra ones keep the 0.2.0 behaviour: the original animation, then a limp body. A final pose of theirs buried deeper than the lift limit is not lifted; the solver pushes it out sideways instead.
- On stairs covered by an invisible ramp the body slides on the ramp, so it touches the step edges but not the treads behind them.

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
- 60 and 240 updates per second give bit-identical poses, and so do two loads of the same state;
- a dying body starts in the clip's pose, stays within 12 units of the clip while its muscles are strong, does not move when its clip ends, and lies where the clip toppled it;
- a body that dies standing on a 50 degree slope and topples downhill lies on the slope when its clip ends (less than 45 units above it), never rises, and is never thrown upwards, powered or not;
- a round that hits a dying body's head moves the head more than 1.4 times as far as the pelvis, the feet or the hands, and a dying body is the same at 60 and 240 updates per second;
- at most 8 bodies are powered at once and the next one starts limp.

`build/bin/check_interface "$ASSET_ROOT"` adds a run on imported data. In chapters 2, 4 and 9 it kills three characters each, with ragdolls on and off, and requires that:

- the clock, random stream, every entity, every animated bone and every actor are byte-identical with and without ragdolls;
- each corpse becomes a ragdoll, the renderers receive its bones, and it comes to rest;
- no joint ends up more than 6 units inside the floor;
- loading the resulting save twice gives the same bodies, and loading it with ragdolls off draws the animated bones.

Set `PUSU_RAGDOLL_LOG=1` to print the level build time, each body's start, lift, hits, release and rest to standard error, and `PUSU_RAGDOLL_LOG=2` to add every part's speed for the first second.

### Steep ground and hits on imported data

`build/bin/check_ragdoll_steep "$D" CHAPTER ...` loads a chapter without a window and stages deaths on a fixed 1/60 s clock. It prints the drawn pelvis around the death and the clip's end and a summary: height above the ground when the clip ends, peak speeds while dying and after, the highest rise, how far the body moves, whether it ended inside the level, and how far it strayed from the clip.

```sh
build/bin/check_ragdoll_steep "$D" 2 --scan                        # steep spots near the enemies
build/bin/check_ragdoll_steep "$D" 2 3281,1045,190,0,9,11          # x,y,z[,yaw[,hit region[,random state]]]: the mound
build/bin/check_ragdoll_steep "$D" 9 --all                         # every enemy dies where it stands
build/bin/check_ragdoll_steep "$D" 2 --crowd 8                     # eight die at once: step cost
RAGDOLL_SHOT="40:Bip01 Head" RAGDOLL_BONES=1 build/bin/check_ragdoll_steep "$D" 2 4426,-174,169,0,-1,7   # a round at the head 0.67 s in
RAGDOLL_KILLSHOT="Bip01 R Calf" build/bin/check_ragdoll_steep "$D" 2 4426,-174,169,0,-1,7                # the killing round hits the calf
RAGDOLL_PASSIVE=1 build/bin/check_ragdoll_steep "$D" 9 --all       # the limp start at the clip's end (more than eight dying)
```

Every enemy of chapters 1 to 14 killed where it stands (364 deaths, actors parked far below the maps left out): the drawn pelvis never rises more than 9 units (it rose up to 49 in version 0.2.0) and the median body moves nothing after its clip ends. On the Surlar 2 sand mound the pelvis is at most 12 units above the ground when the clip ends (it hung up to 123 units in the air and then fell at 400 units per second in 0.2.0).

### In the real game

`checks/ragdoll_view.py` compiles a private copy of the game whose main loop stages a death in view and saves numbered frames from a fixed or body-following camera. The shipped executable is not changed or rebuilt. It must run inside a private display. Chapter 2 (Surlar 2) has every case:

```sh
D=/path/to/native-import
python3 checks/ragdoll_view.py build "$D" out/scan --chapter 2 --scan             # stairs/slope candidates, enemies, explosive props
python3 checks/ragdoll_view.py build "$D" out/stairs --chapter 2 --preset original --preset opengl --preset vulkan --preset traced \
    --site 2218,-790,220 --camera 2400,-680,270 --follow 130,20,80 --shot     # stairs, then three shots from the player's gun
python3 checks/ragdoll_view.py build "$D" out/slope --chapter 2 --site 3281,1045,190 --follow 140,-10,70 --yaw 180   # 44 degree sand mound
python3 checks/ragdoll_view.py build "$D" out/flat --chapter 2 --site 2412,911,100 --camera 2600,880,175 \
    --look 2450,905,75 --shot --barrel 117                                     # flat ground, shots, then the barrel explodes
```

The nearest enemy is moved to the site, every enemy's AI is stopped and the player is kept alive. The kill, the shots (aimed through the real mouse input) and the explosion (the barrel's own damage path, with its blow sound) use the game's normal code. Each preset writes `frame-NNNN.png`, `frames.json` with the body state of every frame, `sheet.png` and `game.log`. Presets `vulkan_off` and `traced_off` are the same with ragdolls off.

The cost table above comes from `--timing`, which runs on the wall clock, takes no screenshots while timing and prints frame-time percentiles for the dying clip, each number of simulating bodies and the bodies at rest (the private display must be 3840×2160 for a 4K window):

```sh
python3 checks/ragdoll_view.py build "$D" out/rest8 --chapter 2 --size 3840x2160 --every 100000 --timing --rest-ms 5000 \
    --preset vulkan --preset vulkan_off --site 2412,911,100 --extra '60,0;120,0;180,0;0,-60;60,-60;120,-60;180,-60' \
    --camera 2700,880,220 --look 2480,880,70
python3 checks/ragdoll_view.py build "$D" out/sim4 --chapter 2 --size 3840x2160 --every 100000 --timing --rest-ms 5000 \
    --preset vulkan --preset vulkan_off --site 2218,-790,220 --extra '0,40;0,80;0,120' --camera 2400,-680,270 --look 2218,-690,150
```

The launcher's "1 Original" preset sets `ragdolls=0`; `checks/launcher_presets.py` checks this (and that Enhanced and Ray-Traced set `ragdolls=1`).
