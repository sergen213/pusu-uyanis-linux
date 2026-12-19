# Ragdoll bodies

Dead enemies become physical bodies the moment they die. While the dying animation plays, the body follows it with its own muscles and takes every hit, and it ends as a limp body that lies on the real ground. This is a native addition. The original game has no ragdolls. The launcher option "Ragdoll bodies" (`ragdolls` in the settings file, on by default) turns it off, and the "1 Original" preset does so too.

## What the player gets

- The dying animation plays on a physical body (in the spirit of Euphoria). Its joints pull towards the animation with strong muscles at first and let go over the clip, so the body gives way and is limp well before the clip ends. On flat ground it follows the animation closely (a few units off at first, up to about 30 units by the end) and lies where the animation leaves it.
- On stairs, a ledge or a steep slope the body falls onto the real ground while it dies, instead of hanging in the air in a pose made for flat ground and dropping at the end. Nothing holds it up: the animation can steer the body sideways and turn it only while some part touches the ground, so a body never flies off a slope. A body lying on ground up to about 33 degrees stays where it fell; on steeper ground it slides. On stairs it falls onto the real steps (not onto the invisible ramp the player walks on), tumbles down them while it still moves and comes to rest against a step.
- A body that dies at the edge of a wall top, a roof, a scaffold or a balcony falls off when its collapse or the rounds carry its weight over the edge, and lands below. One that dies a metre back, or is pushed away from the edge, stays up there. Nothing holds a body back or pulls it over.
- The round that kills an enemy and every later round push the part they hit at the point they hit it, while the enemy is still dying: a head snaps away from the shot, a shot leg kicks out and buckles, a round in the chest staggers the whole body. The hit part and the joint above it go weak for a moment, then the animation pulls them back while its strength fades. A round turns and jerks the part at full strength, but it moves the body as a whole only a little and never upwards, so a burst or shots from below cannot push a body over a crest. An explosion makes a dying body stagger and throws it.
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
- **Level collision.** The brushes the character mover stands on (leaf brushes whose shader has trace mask 0x200) become convex hulls. They are built on a worker thread while the level loads. The three levels measured have 3,100 to 5,900 hulls and take 12 to 40 ms. Solid hulls push a limb out of a wall or floor instead of letting it fall through.
- **Invisible ramps.** The maps smooth stairs and rough ground for the player with invisible brushes (`common/clip` and the `shd_invisible_*` shaders, no solid contents bit). On the Surlar 4 courtyard stairs one such brush is a smooth 27 degree slope over steps 16 units high and 32 deep. An invisible brush whose top lies at most 40 units over real solid geometry under most of it is left out of the bodies' collision, so a body lies on the real steps (46 such brushes in Surlar 2, 886 in Surlar 4). Invisible brushes with nothing solid close under them (invisible walls, floors over gaps) stay.
- **Floor.** A body starts only where there is a floor within 3,000 units below where the actor stood; otherwise (a hole in the level's collision) it keeps the original frozen pose. A body that falls below the bottom of the level stops there. No part moves faster than a free fall from the deepest drop within 150 units of the start plus a metre, and never limited below 20 m/s, so a round can still jerk a head.
- **Open volumes.** The game's sweeps are only stopped on the way into a brush. Some maps wrap whole rooms in a brush with a solid shader, and everything in the room moves freely inside it. A brush that holds both the centre and the feet of an actor's standing hull is treated as open space. A rock or a step that the hull only cuts into stays solid, so a body lands on it instead of falling through it.
- **Props and doors.** Props are loaded into the physics world before a new body spawns, so a chair or crate it dies inside is passable for it from the start. Visible simple objects with trace mask 0x200 are boxes that follow their object, as the mover sees them. A prop the body already lies inside at the hand-off stays passable for that body.
- **Body.** Sixteen parts per character: pelvis, spine, chest, head, upper arms, forearms, hands, thighs, shins and feet. Limbs are capsules and the rest are rounded boxes. Sizes come from that model's own skinned vertices and the joint axes from its own standing pose (`leg/still` with `common/motionless`), so thin, built and fat enemies get different bodies. Mass follows the body's volume, between 55 and 115 kg.
- **Dying.** When an enemy dies (combat state 4) each part starts at its exact place in the first frame of the dying clip, so the drawn body does not change. The game can leave an actor standing with its feet sunk up to 36 units into a brush it ignores (the top of a wall in Surlar 1, 27 units); such a body starts on top of the brush instead, or the solver would squeeze its legs out sideways and over the edge. A seated actor whose legs reach into a desk keeps its place. Every 1/60 s physics step the clip is sampled at that step's game time and each joint motor is aimed at the clip's angle for that joint. The motors are springs with a torque limit per joint (320 N m at a hip, 280 at a knee, 260 in the spine, 45 at the neck, 10 at a wrist, for a 75 kg body), full strength for the first 10 % of the clip and fading smoothly to nothing at 70 %. The pelvis is pulled after the clip's pelvis sideways and turned towards its orientation with a capped push (at most half the body's weight), only while the body touches the level or a prop. Nothing pulls a body up.
- **Hit while dying.** A round gives its part 1.5 times the impulse it gives a lying body (the muscles brace against it), at the point it enters. Rounds that reach one body within a moment (a shotgun's pellets, a burst) share 150 kg m/s for their parts, which comes back at 600 kg m/s per second. Of that, the body as a whole (its centre of mass) keeps at most 60 kg m/s for a 75 kg body (about 45 units/s), coming back at 45 per second, and none upwards; the rest is taken back evenly from every part, which leaves the turn and the jerk of the hit part as they are.
- **Weakness after a hit.** The hit part's joint drops to 10 % strength and the joint above it to about a third, recovering over 0.5 s. A round in a limb or the head cuts the pelvis push to 30 %; one in the pelvis, spine or chest cuts every muscle to 35 % and the pelvis push to nothing for that time, so the whole body staggers. A blast cuts all motors to 20 % and the pelvis push to zero for 0.6 s. The round that kills an enemy reaches its hit box before the body exists, so it is kept and given to the new body in the same frame.
- **End of the clip.** At combat state 5 the motors are switched off on the same bodies, so nothing moves at that moment, and joint friction takes over.
- **More than eight dying at once.** At most 8 bodies are powered at a time. An enemy that dies while eight others are dying plays the original animation and starts as a limp body at the clip's end, as in version 0.2.0: each part starts with the speed it had over the last 50 ms of the clip, joint limits are widened to hold the final pose, and a final pose partly inside the ground is simulated just high enough to be free (up to 48 units, or up to 96 while the pelvis stays at most 24 units above the centre of the standing hull) while the drawn body eases up to it. Bodies restored from a save start the same way.
- **Friction.** On the level and on props a body part has friction 0.65 (clothes on concrete, stone and wood) and a foot 0.5 (a shoe on stone), so a planted foot still swings when the leg is hit. A body lying on ground up to about 33 degrees stays. With 0.39, as in 0.2.0 and 0.2.1, a body lying on the invisible ramp over the Surlar 4 courtyard stairs slid the whole flight; on the real steps it catches on a step. Air slows a falling body only slightly (linear damping 0.05).
- **Rest.** A body sleeps when it stops moving and then costs no simulation. A dying body never sleeps. At most 8 bodies simulate at once besides the dying ones, and the oldest resting body is put to rest first. A body that has not settled after 12 seconds is put to rest. At most 40 bodies stay in the simulation; older ones keep their pose but no longer react to hits.
- **Timing.** The simulation runs in fixed steps of 1/60 s on the game clock and the drawn pose is blended between steps. It behaves the same at 60 and 240 frames per second and with frame generation.
- **Shots.** Each round gives the part it passes through an impulse of 15 + 70 × its body damage: 25 kg m/s for the M4, 40 for the CZ75 and the AK, 57 for the magnum and 50 for each shotgun pellet, within the shared limits above.

## Cost

Measured in Surlar 2 at 3840×2160 on a Ryzen 9 5950X and Radeon RX 7900 XTX (RADV), VSync off, wall-clock time of whole frames (update, draw and present) with eight bodies on flat ground and four on the stairs in view:

| Preset | Ragdolls | 8 bodies at rest | 8 bodies simulating | 4 bodies at rest | 4 bodies simulating |
| --- | --- | --- | --- | --- | --- |
| Enhanced (Vulkan raster) | on | 4.11 ms (p99 4.69) | 4.07 ms (p99 4.71) | 3.12 ms (p99 3.54) | 3.14 ms (p99 3.45) |
| Enhanced (Vulkan raster) | off | 4.09 ms (p99 4.97) | — | 3.12 ms (p99 3.33) | — |
| Ray-Traced | on | 55.3–58.8 ms | 56.1 ms | 44.3 ms | 45.3 ms |
| Ray-Traced | off | 53.9–55.3 ms | — | 41.7 ms | — |

One simulation step of all bodies took at most 0.83 ms. With the raster renderer the difference is within measurement noise.

The ledge check and the shared hit limits cost little: eight bodies dying at once take 0.35 ms per step in Surlar 2 (0.33 in 0.2.1) and 0.43 in Askeri Üs 1 (0.41), at most 0.93 ms (0.98). Ray-Traced at 3840×2160 (one run each, same scenes as the table): eight bodies at rest 55.7 ms per frame with ragdolls on against 51.6 off (0.2.1: 55.2 against 52.1); four bodies at rest 41.7 against 41.0 (0.2.1: 40.3 against 41.9); worst ragdoll step 0.66 ms in both versions. The differences between versions are within the 2 ms that identical runs differ by.

A dying body costs about 0.04 ms of one CPU core per physics step (60 steps a second), clip sampling included. Measured on imported Surlar 2 and Askeri Üs 1 with `check_ragdoll_steep ... --crowd N`: one dying body 0.05 to 0.07 ms per step for the whole world (0.03 ms with no body awake), eight at once 0.32 to 0.41 ms on average and 0.96 ms at most, about 2.5 % of one core while all eight die. A body at rest costs nothing, as before.

With ray tracing, eight bodies at rest cost about 1.5 to 3 ms per frame at 4K (two alternating runs each, two sessions; identical runs differ by up to 2 ms). This is GPU ray work on the bodies themselves, not work redone every frame:

- A body at rest is not stepped, and its drawn bones, frame and culling frame stay bit-identical from frame to frame (`checks/ragdoll_view.py --timing` checks this).
- The ray-tracing acceleration structure build is 0.33 ms per frame with or without ragdolls. Its cache keeps a body's structure because the skinned vertices do not change. CPU skinning, structure preparation and upload take the same time as for frozen bodies (the renderer skins every skinned model each frame either way).
- Without ray-traced ambient occlusion and contact shadows the difference drops to about 0.75 ms (33.7 against 33.0 ms). Those short rays from the floor around a body that lies flat on it find the body. The frozen original bodies hang in the air or sink into the floor, which probably leaves less floor near them.

Building the level collision for Surlar 2 (3,096 hulls) takes 13 ms on a worker thread while the level loads.
- **Falls from a post (a deliberate difference from the original, ragdolls on only).** Two enemies stand high up: `bot_surlar_1_11` on a wall top in Surlar 1 and `bot_surlar_2_3` on the scaffold in Surlar 2 (Harabe). Their `_on_dead` scripts (`surlar_1.pcs`, `surlar_2.pcs`) hide the enemy, show `<name>_anim_demo` at the post and play an authored fall on it (`anm_chr_dusen_adam`, `anm_chr_dusen_adam_surlar_2`), which stays where it lands at the foot of the post. The original's combat movement can walk such an enemy off its post: 0043ca40 moves an attacking bot (0043a4f0, 0043a500, 0043a510, 0043a520) gated only by 0043b140, which tests the position's z against 0 (DAT_00475654 = 0.0), not by its AI radius of 0 (that only stops path requests in 0043c160); the path step 0043b450 grounds a 30-unit step up to 1000 units down through 0043a2f0 (DAT_00475428 = 1000.0); and the mover (0041e230) has no ledge test. Killed after that, in the original and with ragdolls off, its body vanishes where it died and a body falls from the empty post, several hundred units away. With ragdolls on, an enemy that died more than 150 units from its demo is drawn where its own ragdoll fell and the demo is not drawn. Only drawing changes (`Game::ragdoll_visible`): the script still hides and shows both entities, the demo still plays its clip (and any sound in it) at the post, and game state and saves are the same. The rule is read from the game state every frame, so a save loaded after such a death draws the body, not the demo. Died on its post, the authored fall plays as before.
- **Saves.** Ragdoll state is not saved and the save format is unchanged. After loading, every corpse falls again from its final dying pose and is simulated to rest before the first frame. The same save always shows the same bodies. They can lie a little differently from when the game was saved.
- **Scripts.** A script that hides an actor hides its ragdoll. A script that moves, rotates, animates or deletes a dead actor gets the original frozen body back.

## Limits

- The player's own death keeps the original camera sequence and animation.
- The player and living enemies walk through bodies, as in the original.
- Props are simple boxes. A body can rest on an invisible box corner of a round or hollow object.
- The muscles cannot fully follow an animation that walks the body into a wall or a rock: the body stops against it.
- When more than eight enemies die at once, the extra ones keep the 0.2.0 behaviour: the original animation, then a limp body. A final pose of theirs buried deeper than the lift limit is not lifted; the solver pushes it out sideways instead.
- Invisible walls the player cannot pass (`common/clip` with nothing solid under its top) also stop bodies.
- A body that dies over a hole in the level's collision keeps the original frozen pose.

## Checks

`ctest -R ragdoll` runs `checks/ragdoll.cpp` without game data or a GPU, on a synthetic character and synthetic levels. It checks that:

- the first drawn pose equals the animated pose;
- a standing body collapses, keeps its bone lengths, stays above the floor and falls asleep;
- knees and elbows never bend the wrong way;
- a body lying on flat ground moves less than 14 units and one hovering over a 31 degree flight of stairs comes down onto it;
- under an invisible ramp over the same flight it lies on the steps, at least 4 units deeper than on a drawn ramp;
- a body on a 50 degree slope slides down;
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

Set `PUSU_RAGDOLL_LOG=1` to print the level build time, each body's start, lift, hits, release and rest to standard error, `PUSU_RAGDOLL_LOG=2` to add every part's speed for the first second, and `PUSU_RAGDOLL_LOG=3` to add one line per body and physics step (`rdstep`: pelvis place and speed, fastest part, parts touching, deepest contact, pelvis drive, joint motors), one per round or blast (`rdimpulse`) and one per start (`rdspawn`: deepest start inside the level).

### Real play on imported data

`build/bin/check_ragdoll_play "$D" SOURCE --kill ...` leaves every enemy where the game put it, with its AI running, and has the player shoot it with a real weapon through the real mouse and firing path from a place in sight (pistols let the trigger go between rounds), then keep firing into the dying body. SOURCE is a chapter or a `.psv` save. `--rate 60|240|fg` sets the frame pacing (`fg`: 7 to 14 ms frames with a 25 to 45 ms hitch about once in 64 frames, as with frame generation on a 240 Hz display). `--sites` lists every enemy with the steepest ground within 150 units of where it stands and walks.

```sh
build/bin/check_ragdoll_play "$D" 4 --sites
build/bin/check_ragdoll_play "$D" 4 --kill --rate fg --weapon uzi --aim head --from below --after 12      # every enemy
JOBS=8 python3 checks/ragdoll_play.py sweep build "$D" after.jsonl 1,2,3,4 60,240,fg chest,head any,below now magnum
python3 checks/ragdoll_play.py report before.jsonl after.jsonl
```

`--kill --enable --still` turns an enemy on and keeps it standing where it is (or where `RAGDOLL_PLACE=name:x,y,z` puts it); `--push x,y` shoots it from the side that pushes it towards that point. `--expect fall,MIN,MAX,REACH` requires the pelvis to end MIN to MAX units below where it died and at most REACH from it sideways; `--expect stay,TRAVEL` within TRAVEL. Both also require that the pelvis never rises more than 30 units, that the body rests within 10 s and that neither pelvis nor head ends inside a solid brush. `--edges` lists every enemy's nearest drops of 90 units or more within 320 units, `--stairs x,y,z R` the brushes and drawn steps around a point and `--profile x,y,z dx,dy LEN` the ground along a line.

`ctest -R ragdoll_real` (with `PUSU_ASSET_ROOT`) stages real deaths with the player's magnum: at the Surlar 2 scaffold edge and on the Surlar 1 wall top, pushed outward, the body falls the full height (400 to 600 and 300 to 450 units) and lands within 300 units; on its scaffold post and a metre back from the wall top, pushed inward, it stays (within 120 units); on 15 and 18 degree hills it stays (within 100); at the top of the Surlar 4 courtyard flight, pushed down it, it goes at least 60 units down the steps and stays on the flight. On its post that enemy's own body is hidden by its script, which plays the authored fall instead (see "Falls from a post"); the tests still measure its body, which is drawn when the enemy dies away from the post. `ctest -R 'ragdoll_real_(harabe|wall)_'` covers those two enemies: killed off the post (`RAGDOLL_PLACE`, where the owner's Harabe save had `bot_surlar_2_3`), on the post, and with ragdolls off.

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

Results against version 0.2.0 (same places, clips and random states):

| | 0.2.0 | Now |
| --- | --- | --- |
| Surlar 2 sand mound, 3 places × 12 turns × 4 random states × 2 hit regions: height of the pelvis over the ground when the clip ends | median 16, up to 123 units (hanging in the air) | median 8, up to 41 |
| Same: highest rise of the drawn pelvis | up to 20 units | up to 1.8 |
| Same: movement in the first 0.5 s after the clip ends | median 32, up to 107 units, at up to 399 units/s | median 0.1, up to 107 (bodies still sliding down) |
| Surlar 2 stairs, 2 places, 192 deaths: highest rise | up to 46 units (lifted out of the steps, then dropped) | up to 3.6 |
| Every enemy of chapters 1 to 14 killed where it stands (364, actors parked far below the maps left out): highest rise | up to 49 units, 15 bodies over 10 | up to 9.1, none over 10 |
| Same: falls through the level | one (Mağara 2, in a rock the enemy stands in) | none |

Bodies on the mound and the stairs still slide down: from the kill to rest the mound body travels 147 units sideways and 167 down (0.2.0: 115 and 167), the stairs body 209 and 146 (0.2.0: 222 and 142). They now slide while the clip plays instead of after it.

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

Rounds and blasts while the enemy dies (the contact sheets in the next section come from these runs):

```sh
for hit in none "Bip01 Head" "Bip01 R Calf" "Bip01 Spine1"; do
    python3 checks/ragdoll_view.py build "$D" "out/$hit" --chapter 2 --preset opengl --preset vulkan --preset traced \
        --site 2412,911,100 --camera 2412,1070,170 --look 2412,911,100 --seed 7 --barrel 117 \
        --hit "$hit" --hit-at 600 --every 30 --window 300,2000
done
python3 checks/ragdoll_view.py build "$D" out/blast --chapter 2 --preset vulkan --site 2412,911,100 --camera 2412,1070,170 \
    --look 2412,911,100 --seed 7 --barrel 117 --hit none --blast-at 600 --every 30 --window 300,2000
```

`--hit BONE` stands the player in sight of the enemy, calibrates the real mouse, kills the enemy and, `--hit-at` ms later, aims the player's own gun at the middle of that bone and fires `--rounds` rounds through the normal firing code. The view is aimed at the world behind the bone on the gun's line, because the round leaves the gun, not the camera. `--hit none` stages the same death without rounds. `--blast-at` blows up `--barrel` that long after the kill. `--window` saves every frame in that span after the kill.

The nearest enemy is moved to the site, every enemy's AI is stopped and the player is kept alive. The kill, the shots (aimed through the real mouse input) and the explosion (the barrel's own damage path, with its blow sound) use the game's normal code. Each preset writes `frame-NNNN.png`, `frames.json` with the body state of every frame, `sheet.png` and `game.log`. Presets `vulkan_off` and `traced_off` are the same with ragdolls off.

The cost table above comes from `--timing`, which runs on the wall clock, takes no screenshots while timing and prints frame-time percentiles for the dying clip, each number of simulating bodies and the bodies at rest (the private display must be 3840×2160 for a 4K window):

```sh
python3 checks/ragdoll_view.py build "$D" out/rest8 --chapter 2 --size 3840x2160 --every 100000 --timing --rest-ms 5000 \
    --preset vulkan --preset vulkan_off --site 2412,911,100 --extra '60,0;120,0;180,0;0,-60;60,-60;120,-60;180,-60' \
    --camera 2700,880,220 --look 2480,880,70
python3 checks/ragdoll_view.py build "$D" out/sim4 --chapter 2 --size 3840x2160 --every 100000 --timing --rest-ms 5000 \
    --preset vulkan --preset vulkan_off --site 2218,-790,220 --extra '0,40;0,80;0,120' --camera 2400,-680,270 --look 2218,-690,150
```

### What the runs showed

**Real play, chapters 1 to 4 (version 0.2.1 against now).** Every enemy of Surlar 1 to 4, at the chapter start and in nine saves from play, killed where it stands with its AI running, by the player's magnum (1,726 deaths), Uzi with twelve more rounds into the dying body (1,145) and shotgun (286), at 60 Hz, 240 Hz and with frame-generation pacing, aimed at the chest or the head, from level ground or from below. A launch is an upward pelvis speed over 100 units/s after the body first touched something, more than 60 units through the air, or more than 200 units of travel.

| | 0.2.1 | Now |
| --- | --- | --- |
| Launches, magnum / Uzi / shotgun | 132 / 100 / 55 | 5 / 1 / 0 |
| Longest flight through the air | 462 units | 35 |
| Longest travel from the place of death | 627 units | 211 |
| Highest rise of the drawn pelvis | 10 units | 3.7 |

What 0.2.1 got wrong, from 0.2.0 on: a body slipped on anything steeper than 21 degrees (friction 0.39), so on the Surlar 4 courtyard stairs, covered by an invisible 27 degree ramp, it slid the whole flight, 600 units; a body whose feet the game leaves sunk 27 units into the top of the Surlar 1 wall was squeezed out sideways and fell 380 units; and rounds, the shotgun's pellets and Uzi bursts most of all, pushed whole bodies over the Surlar 2 scaffold edge (530 units down). The remaining launches are a limb landing hard (upward speeds of 106 to 127 units/s with no rise) and one Uzi death that tumbles 211 units down the courtyard stairs without leaving them.

Before and after contact sheets of these three places (Vulkan, OpenGL and Ray-Traced, a frame every 200 ms from the kill to rest) come from `checks/ragdoll_view.py` with `--site -4479,4897,-817` (chapter 4), `--site 3030,489,601` (chapter 2) and `--site 6126,-1748,457` (chapter 1). With them the pelvis ends 149, 45 and 25 units from where the enemy died (0.2.1: 601, 541 and 403).

On Surlar 2 (dying clip `dying_oy_01`, magnum, Vulkan, OpenGL and Ray-Traced, the same physics on all three):

- **Head**: the head snaps away from the gun within 33 ms. By 167 ms the body folds forward, and by 600 ms it lies on the ground while the unhit body still stands, swaying.
- **Leg** (right calf): the shot leg kicks back within 67 ms, the body drops onto its knee at 267 ms and falls forward.
- **Chest**: the whole body staggers and folds from the waist, then falls sideways by 600 ms.
- **Blast** (barrel 75 units away): the body is thrown up and out of view within 267 ms.

In version 0.2.0 the Surlar 2 stairs body rose 37 units after its clip ended (upwards at up to 188 units/s) and sat up against the railing. Now it lies on the steps when the clip ends, never rises, and comes to rest close to where it did before. On the sand mound 0.2.0 left the body's lowest joint 117 units above the ground when the clip ended; now it is 2.

With the "1 Original" preset, every frame of both scenes is pixel-identical to version 0.2.0 (86 frames). One Ray-Traced run with the Khronos validation layer (a chest hit, a second round and a blast while the enemy dies) reported no validation errors.

The launcher's "1 Original" preset sets `ragdolls=0`; `checks/launcher_presets.py` checks this (and that Enhanced and Ray-Traced set `ragdolls=1`).
