"""Opt-in in-game ragdoll check: kill an enemy in view and capture its fall frame by frame.

Builds a private copy of the game (the shipped executable is never written) whose main loop
stages one death at a chosen place, renders it from a fixed camera and saves numbered frames.

  scan:  print stairs/slope candidates, enemies and explosive props of a chapter, with a frame per candidate
  kill:  move the nearest enemy to --site, kill it, capture its dying clip, ragdoll and rest;
         optionally shoot the corpse with the player's own weapon (--shot) and blow up an
         explosive prop next to it (--barrel)

Run inside a private display only (see docs/RAGDOLLS.md).
"""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

PRESETS = {
    # Launcher presets (src/launcher_main.cpp apply_preset); "original" is the "1 Original" preset.
    "original": "renderer=opengl\nmsaa=0\nanisotropy=1\nbloom=0\nhdr_tonemapping=0\nragdolls=0\nray_tracing=0\n",
    "opengl": "renderer=opengl\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nragdolls=1\nray_tracing=0\n",
    "vulkan": "renderer=vulkan\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nragdolls=1\nray_tracing=0\n",
    "vulkan_off": "renderer=vulkan\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nragdolls=0\nray_tracing=0\n",
    "traced": ("renderer=vulkan\nmsaa=4\nanisotropy=16\nbloom=1\nhdr_tonemapping=1\nragdolls=1\nray_tracing=1\n"
               "ray_shadows=1\nray_reflections=1\nray_ao=1\nray_ao_filter=1\nray_contacts=1\nray_gi=1\n"
               "ray_area_lights=1\n"),
}
PRESETS["traced_off"] = PRESETS["traced"].replace("ragdolls=1", "ragdolls=0")
# Ray-Traced without contact shadows and ambient occlusion (the rays that see skinned bodies most).
PRESETS["traced_plain"] = PRESETS["traced"].replace("ray_ao=1", "ray_ao=0").replace("ray_contacts=1", "ray_contacts=0")
PRESETS["traced_plain_off"] = PRESETS["traced_plain"].replace("ragdolls=1", "ragdolls=0")

HEADER = r"""
#include "game.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
namespace pusu {
struct RagdollViewProbe {
    using State = Game::Entity::Ragdoll::State;
    enum Phase { waiting, placed, dying, shooting, blasting, finished };
    static inline Phase phase = waiting;
    static inline bool scan = false, shot = false, done = false, capture = false, loaded = false;
    static inline std::uint32_t frame = 0, every = 2, start_tick = 0, phase_tick = 0, rest_tick = 0;
    static inline std::uint32_t bot = 0, barrel = 0, fired = 0;
    // RV_HIT=bone (or "none"): rounds from the player's gun at that bone while the enemy dies,
    // RV_ROUNDS of them from RV_HIT_AT ms after the kill; RV_BLAST_AT: the barrel blows then.
    static inline std::string hit_bone;
    static inline bool hitting = false, calibrated = false, blasted = false;
    static inline std::uint32_t hit_at = 500, rounds = 1, blast_at = 0, kill_tick = 0;
    static inline Vec3 site{}, camera{}, look{}, shooter{};
    static inline bool fixed_camera = false, has_shooter = false, look_given = false, follow = false;
    static inline Vec3 follow_offset{}, followed{};
    static inline float player_health = 0;
    // RV_REALTIME: the game clock follows the wall clock (for frame timing) instead of 1/30 s per frame.
    static inline const bool fixed_step = std::getenv("RV_REALTIME") == nullptr;
    static inline std::vector<std::uint32_t> others; // RV_EXTRA: more enemies killed with the first.
    static inline bool timing = false, captured = false;
    static inline std::uint32_t rest_ms = 1000;
    static inline std::chrono::steady_clock::time_point last_frame{};
    static inline std::map<std::string, std::vector<double>> frame_ms, step_ms;
    static inline std::vector<std::pair<Vec3, Vec3>> views; // scan: camera, target
    static inline std::size_t view = 0;
    // Aim calibration for the player's mouse: degrees per mouse unit per frame.
    static inline int aim_step = 0;
    static inline float gain_x = 0, gain_y = 0, yaw0 = 0, pitch0 = 0;

    static Vec3 env3(const char* name, bool& ok) {
        ok = false;
        const char* text = std::getenv(name);
        Vec3 v{};
        if (text && std::sscanf(text, "%f,%f,%f", &v.x, &v.y, &v.z) == 3) ok = true;
        return v;
    }
    static Vec3 at(const Matrix& m) { return {m[12], m[13], m[14]}; }
    static float ground(Game& g, Vec3 p, float up, float down, Vec3* normal = nullptr) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        if (!t.hit || t.fraction <= 0) return NAN;
        if (normal) *normal = t.normal;
        return t.end.z;
    }
    static bool clear(Game& g, Vec3 a, Vec3 b) {
        const auto t = g.collision_->trace(a, b, Bounds{}, 0x200);
        return !t.hit;
    }
    static float free_distance(Game& g, Vec3 from, Vec3 direction, float limit) {
        const Bounds hull{{-6, -6, -6}, {6, 6, 6}};
        const auto t = g.collision_->trace(from, from + direction * limit, hull, 0x200);
        return t.hit ? t.fraction * limit : limit;
    }
    // Side or diagonal view of `target` with the most free space.
    static Vec3 pick_camera(Game& g, Vec3 target, Vec3 along, float reach = 260) {
        Vec3 best = target + Vec3{0, 0, 200};
        float best_free = -1;
        for (int i = 0; i < 16; ++i) {
            const float a = float(i) * 0.39269908f;
            for (float elevation : {0.45f, 0.7f}) {
                Vec3 d{std::cos(a), std::sin(a), elevation};
                d = normalized(d);
                const float side = 1.0f - std::fabs(dot(normalized(Vec3{d.x, d.y, 0}), along)) * 0.5f;
                const float f = free_distance(g, target, d, 320) * side;
                if (f > best_free) { best_free = f; best = target + d * std::max(60.0f, std::min(free_distance(g, target, d, 320) - 24, reach)); }
            }
        }
        return best;
    }
    static void set_camera(RenderCamera& c, Vec3 position, Vec3 target) {
        const Vec3 z = normalized(position - target);
        const Vec3 x = normalized(cross(Vec3{0, 0, 1}, z));
        const Vec3 y = cross(z, x);
        c.position = position;
        c.frame0 = {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, position.x, position.y, position.z, 1};
        c.view = inverse_rigid(c.frame0);
    }
    static void candidates(Game& g, Vec3 center, int& printed, std::vector<Vec3>& taken) {
        const float eye = center.z + 40;
        const Vec3 top{center.x, center.y, eye};
        static const Vec3 dirs[8] = {{1, 0, 0}, {.7071f, .7071f, 0}, {0, 1, 0}, {-.7071f, .7071f, 0},
                                     {-1, 0, 0}, {-.7071f, -.7071f, 0}, {0, -1, 0}, {.7071f, -.7071f, 0}};
        struct Found { Vec3 p, d; float drop; int jumps; bool stairs; };
        std::vector<Found> found;
        for (int gy = -56; gy <= 56; ++gy) for (int gx = -56; gx <= 56; ++gx) {
            const Vec3 q{center.x + gx * 32.f, center.y + gy * 32.f, eye};
            if (gx * gx + gy * gy > 56 * 56 || !clear(g, top, q)) continue;
            const float h0 = ground(g, q, 0, 700);
            if (std::isnan(h0)) continue;
            for (const auto& d : dirs) {
                float h[11]; h[0] = h0; bool ok = true;
                for (int k = 1; k <= 10 && ok; ++k) {
                    const Vec3 s = q + d * (16.f * k);
                    ok = clear(g, q, s);
                    if (ok) { h[k] = ground(g, s, 0, 700); ok = !std::isnan(h[k]); }
                }
                if (!ok) continue;
                int jumps = 0; float worst = 0; bool mono = true;
                for (int k = 0; k < 8; ++k) {
                    const float step = h[k] - h[k + 1];
                    if (step < -1) mono = false;
                    if (step >= 5) ++jumps;
                    worst = std::max(worst, step);
                }
                const float drop = h[0] - h[8];
                if (!mono || drop < 48 || drop > 200 || worst > 30) continue;
                Vec3 n{};
                ground(g, q + d * 48.f, 0, 700, &n);
                const bool stairs = jumps >= 3;
                const bool slope = jumps == 0 && drop / 128 >= .45f && n.z > .5f && n.z < .93f;
                if (stairs || slope) found.push_back({{q.x, q.y, h0}, d, drop, jumps, stairs});
            }
        }
        std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.drop > b.drop; });
        for (const auto& f : found) {
            bool near = false;
            for (const auto& t : taken) near |= length(t - f.p) < 160;
            if (near || printed >= 12) continue;
            taken.push_back(f.p);
            ++printed;
            const Vec3 mid = f.p + f.d * 48.f + Vec3{0, 0, -f.drop * .35f + 20};
            views.push_back({pick_camera(g, mid, f.d), mid});
            std::cerr << "RV candidate " << (f.stairs ? "stairs" : "slope") << ' ' << f.p.x << ',' << f.p.y << ',' << f.p.z
                      << " dir " << f.d.x << ',' << f.d.y << " drop " << f.drop << " jumps " << f.jumps
                      << " view " << views.size() - 1 << " camera " << views.back().first.x << ',' << views.back().first.y
                      << ',' << views.back().first.z << " look " << mid.x << ',' << mid.y << ',' << mid.z << '\n';
        }
    }
    static void survey(Game& g) {
        const auto* player = g.actors_.player();
        std::cerr << "RV level " << g.level_name_ << " player " << player->position.x << ',' << player->position.y << ','
                  << player->position.z << '\n';
        std::vector<Vec3> centers{player->position}, taken;
        for (const auto& e : g.entities_) {
            if (!e.alive) continue;
            if (e.kind == 1 && e.handle != g.player_) {
                const auto* a = g.actors_.find(e.handle);
                if (!a) continue;
                const float h = ground(g, a->position, 0, 400);
                std::cerr << "RV bot " << e.handle << ' ' << e.name << " at " << a->position.x << ',' << a->position.y << ','
                          << a->position.z << " ground " << h << " state " << a->combat_state << " alive " << a->alive << '\n';
                if (a->alive && centers.size() < 6) centers.push_back(a->position);
            } else if (e.kind == 0 && e.explosion_radius > 0 && e.health < 1e30f) {
                std::cerr << "RV barrel " << e.handle << ' ' << e.name << " at " << e.position.x << ',' << e.position.y << ','
                          << e.position.z << " radius " << e.explosion_radius << " damage " << e.explosion_damage
                          << " health " << e.health << '\n';
            }
        }
        int printed = 0;
        for (const auto& c : centers) candidates(g, c, printed, taken);
        // RV_PROFILE=x0,y0,x1,y1,z: ground heights every 8 units along a line, traced down from z.
        float x0, y0, x1, y1, z;
        if (const char* p = std::getenv("RV_PROFILE"); p && std::sscanf(p, "%f,%f,%f,%f,%f", &x0, &y0, &x1, &y1, &z) == 5) {
            const int n = int(std::hypot(x1 - x0, y1 - y0) / 8);
            std::ostringstream out, names;
            std::string_view last;
            for (int i = 0; i <= n; ++i) {
                const float t = n ? float(i) / n : 0;
                const Vec3 p{x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, z};
                out << ' ' << std::lround(ground(g, p, 0, 600));
                for (const std::uint32_t mask : {0x200u, 0xffffffffu}) {
                    const auto hit = g.collision_->trace(p, p - Vec3{0, 0, 600}, Bounds{}, mask);
                    if (hit.hit && hit.shader_name != last) { last = hit.shader_name; names << ' ' << i << ':' << std::hex << mask << std::dec << ':' << hit.shader_name << '@' << hit.end.z; }
                }
            }
            std::cerr << "RV profile" << out.str() << "\nRV profile shaders" << names.str() << '\n';
        }
    }
    static Game::Entity* corpse(Game& g) { return bot ? &g.entities_[bot - 1] : nullptr; }
    // Drawn pelvis: the ragdoll's, or the frozen animated body without ragdolls.
    // Drawn world position of a named bone of the staged enemy.
    static bool bone_point(Game& g, const std::string& name, Vec3& out) {
        const auto* e = corpse(g);
        for (std::size_t p = 0; p != e->model.parts.size(); ++p) {
            const auto& part = e->model.parts[p];
            if (!part.mesh || part.pose.size() != part.mesh->bones.size()) continue;
            const bool rag = e->ragdoll.state == State::active && e->ragdoll.part == p;
            const auto at = [&](std::size_t b) {
                return rag ? transform_point(multiply(e->ragdoll.world, e->ragdoll.pose[b]), {})
                           : transform_point(multiply(g.actors_.frame(bot, 1), part.pose[b]), {});
            };
            for (std::size_t b = 0; b != part.mesh->bones.size(); ++b) {
                if (part.mesh->bones[b].name != name) continue;
                // The middle of the bone: halfway to its first child (a head bone starts at the neck).
                out = at(b);
                for (std::size_t c = 0; c != part.mesh->bones.size(); ++c)
                    if (part.mesh->bones[c].parent == std::int32_t(b)) {
                        out = (out + at(c)) * .5f;
                        break;
                    }
                return true;
            }
        }
        return false;
    }
    static Vec3 body_point(Game& g) {
        const auto* e = corpse(g);
        if (e->ragdoll.state == State::active && e->ragdoll.pose.size() > 1)
            return transform_point(multiply(e->ragdoll.world, e->ragdoll.pose[1]), {});
        for (const auto& part : e->model.parts)
            if (part.pose.size() > 1) return transform_point(multiply(g.actors_.frame(bot, 1), part.pose[1]), {});
        return g.actors_.find(bot)->position;
    }
    static void report(Game& g, const char* label) {
        std::ostringstream out;
        out << "RV frame " << frame << " tick " << g.game_tick_ << " phase " << label;
        if (auto* e = corpse(g)) {
            const auto* a = g.actors_.find(bot);
            out << " combat " << (a ? a->combat_state : -1) << " ragdoll " << int(e->ragdoll.state);
            if (g.ragdolls_) { const auto s = g.ragdolls_->stats(); out << " awake " << s.awake << " steps " << s.steps; }
            const bool rag = e->ragdoll.state == State::active;
            const Matrix world = rag ? e->ragdoll.world : g.actors_.frame(bot, 1);
            std::size_t skinned = 0;
            while (skinned + 1 < e->model.parts.size() && e->model.parts[skinned].pose.empty()) ++skinned;
            const auto& bones = rag ? e->ragdoll.pose : e->model.parts[skinned].pose;
            float lowest = 1e9f, below = NAN; Vec3 pelvis{};
            for (std::size_t i = 0; i < bones.size(); ++i) {
                const Vec3 p = transform_point(multiply(world, bones[i]), {});
                if (i == 1) pelvis = p;
                if (p.z < lowest) { lowest = p.z; below = p.z - ground(g, p, 30, 300); }
            }
            out << " pelvis " << pelvis.x << ',' << pelvis.y << ',' << pelvis.z << " lowest " << lowest << " clearance " << below;
            const Vec3 o = at(e->ragdoll.owner);
            out << " owner " << o.x << ',' << o.y << ',' << o.z;
        }
        std::cerr << out.str() << '\n';
    }
    static inline std::chrono::steady_clock::time_point steered{};
    static inline std::string last_label;
    static inline std::map<std::string, std::vector<double>> update_ms;
    static void steer(Game& g, GameInput& input) {
        steer_body(g, input);
        steered = std::chrono::steady_clock::now();
    }
    static void steer_body(Game& g, GameInput& input) {
        ++frame;
        if (!g.controlled_player()) return;
        auto* player = g.actors_.player();
        if (!start_tick) {
            start_tick = g.game_tick_;
            player_health = player->health;
            scan = std::getenv("RV_SCAN") != nullptr;
            shot = std::getenv("RV_SHOT") != nullptr;
            if (const char* n = std::getenv("RV_HIT")) { hit_bone = n; hitting = true; }
            if (const char* n = std::getenv("RV_HIT_AT")) hit_at = std::uint32_t(std::atoi(n));
            if (const char* n = std::getenv("RV_ROUNDS")) rounds = std::uint32_t(std::atoi(n));
            if (const char* n = std::getenv("RV_BLAST_AT")) blast_at = std::uint32_t(std::atoi(n));
            if (const char* n = std::getenv("RV_EVERY")) every = std::max(1, std::atoi(n));
            bool ok;
            site = env3("RV_SITE", ok);
            camera = env3("RV_CAMERA", fixed_camera);
            look = env3("RV_LOOK", look_given);
            shooter = env3("RV_SHOOTER", has_shooter);
            follow_offset = env3("RV_FOLLOW", follow);
            if (const char* n = std::getenv("RV_BARREL")) barrel = std::uint32_t(std::atoi(n));
            timing = std::getenv("RV_TIMING") != nullptr;
            if (const char* n = std::getenv("RV_REST_MS")) rest_ms = std::uint32_t(std::atoi(n));
        }
        player->health = player_health; // The player must survive the staging.
        // RV_LOAD=save.psv: load it first; RV_LOOK_ONLY: then just show the game's own camera.
        if (const char* save = std::getenv("RV_LOAD"); save && !loaded) {
            loaded = true;
            g.load(save);
            std::cerr << "RV loaded " << save << '\n';
            return;
        }
        if (std::getenv("RV_LOOK_ONLY")) {
            player = g.actors_.player();
            if (frame % 30 == 0)
                std::cerr << "RV player " << player->position.x << ',' << player->position.y << ',' << player->position.z << " camera "
                          << g.camera_.position.x << ',' << g.camera_.position.y << ',' << g.camera_.position.z << " forward "
                          << -g.camera_.frame0[8] << ',' << -g.camera_.frame0[9] << ',' << -g.camera_.frame0[10] << '\n';
            if (frame > 400) done = true;
            return;
        }
        if (scan) return;
        if (timing) measure(g);
        const std::uint32_t since = g.game_tick_ - phase_tick;
        if (phase == waiting && g.game_tick_ - start_tick >= 1000) {
            // Freeze every enemy so the scene stays the same; pick the one nearest the site.
            float best = 1e30f;
            for (const auto& e : g.entities_) {
                if (!e.alive || e.kind != 1 || e.handle == g.player_) continue;
                auto* a = g.actors_.find(e.handle);
                if (!a) continue;
                a->ai.enabled = false;
                if (a->alive && a->combat_state == 0 && length(a->position - site) < best) { best = length(a->position - site); bot = e.handle; }
            }
            if (!bot) throw std::runtime_error("No living enemy to stage");
            // Sites are given roughly; stand on the ground below them.
            if (const float h = ground(g, site, 60, 300); !std::isnan(h)) site.z = h;
            if (has_shooter) if (const float h = ground(g, shooter, 60, 300); !std::isnan(h)) shooter.z = h;
            if (!look_given) look = site + Vec3{0, 0, 20};
            auto* a = g.actors_.find(bot);
            const float offset = a->position.z - ground(g, a->position, 0, 400);
            if (std::isnan(offset)) throw std::runtime_error("Enemy is not standing on ground");
            g.actors_.set_position(bot, site + Vec3{0, 0, offset});
            if (const char* yaw = std::getenv("RV_YAW")) g.host_rotate(bot, 0, float(std::atof(yaw)), true); // The script path.
            stage_others(g, offset);
            if (!fixed_camera) camera = pick_camera(g, look, {0, 0, 0}, 170);
            std::cerr << "RV staged " << bot << ' ' << g.entities_[bot - 1].name << " offset " << offset << " site " << site.x
                      << ',' << site.y << ',' << site.z << " camera " << camera.x << ',' << camera.y << ',' << camera.z << '\n';
            phase = placed; phase_tick = g.game_tick_;
        } else if (phase == placed && hitting && !calibrated) {
            // Stand the player on open ground in sight of the enemy and calibrate the mouse first.
            if (!has_shooter) {
                has_shooter = pick_shooter(g);
                if (!has_shooter) throw std::runtime_error("No place to shoot from");
                const float offset = player->position.z - ground(g, player->position, 0, 400);
                g.actors_.set_position(g.player_, shooter + Vec3{0, 0, offset});
                std::cerr << "RV shooter " << shooter.x << ',' << shooter.y << ',' << shooter.z << '\n';
            }
            if (since >= 400) calibrated = aim(g, input, body_point(g)) || aim_step > 60;
            if (calibrated) phase_tick = g.game_tick_ - 400;
        } else if (phase == placed && since >= 400) {
            // RV_REGION / RV_SEED pick the dying clip (hit region 9 is the frontal bank).
            if (const char* n = std::getenv("RV_REGION")) g.actors_.find(bot)->hit_region = std::atoi(n);
            if (const char* n = std::getenv("RV_SEED")) g.actors_.random_state_ = std::uint32_t(std::atoll(n));
            g.actors_.hurt(bot, 100000, g.player_);
            std::cerr << "RV clip " << g.actors_.find(bot)->animation << '\n';
            kill_tick = g.game_tick_;
            for (const auto other : others) g.actors_.hurt(other, 100000, g.player_);
            std::cerr << "RV killed " << bot << " and " << others.size() << " more at tick " << g.game_tick_ << '\n';
            phase = dying; phase_tick = g.game_tick_;
        } else if (phase == dying && hitting && (g.game_tick_ - kill_tick < hit_at + 4000)) {
            const std::uint32_t after = g.game_tick_ - kill_tick;
            Vec3 target{};
            if (hit_bone != "none" && bone_point(g, hit_bone, target)) {
                // The round leaves the gun (combat_origin in game_actors.cpp: 49 units up, 20 ahead) towards the
                // point the view meets the world. Aim the view at the world behind the bone on the
                // gun's line through it, so the round passes through the bone.
                const Vec3 gun = at(player->orientation) + Vec3{0, 0, player->fully_crouched ? 32.6735f : 49.084f} +
                                 transform_vector(player->orientation, {0, 0, -1}) * 20.f;
                const Vec3 line = normalized(target - gun);
                const auto behind = g.collision_->trace(target, target + line * 5000.f, Bounds{}, 0x400);
                const bool aimed = aim(g, input, behind.hit ? behind.end : target + line * 5000.f);
                if (aimed && fired < rounds && after >= hit_at + fired * 250) {
                    input.fire = true;
                    ++fired;
                    report(g, "round");
                    std::cerr << "RV round " << fired << " at " << hit_bone << " " << after << " ms after the kill, tick " << g.game_tick_ << '\n';
                }
            }
            if (blast_at && !blasted && after >= blast_at) { begin_blast(g); blasted = true; std::cerr << "RV blast tick " << g.game_tick_ << '\n'; }
        } else if (phase == dying) {
            const bool resting = corpses_down(g) && (!g.ragdolls_ || g.ragdolls_->stats().awake == 0);
            if (resting && !rest_tick) { rest_tick = g.game_tick_; std::cerr << "RV rest at tick " << g.game_tick_ << '\n'; }
            if ((rest_tick && g.game_tick_ - rest_tick >= rest_ms) || since >= 25000) {
                if (shot && !has_shooter) has_shooter = pick_shooter(g);
                phase = hitting ? finished : shot && has_shooter ? shooting : barrel ? blasting : finished;
                phase_tick = g.game_tick_;
                if (phase == shooting) {
                    std::cerr << "RV shooter " << shooter.x << ',' << shooter.y << ',' << shooter.z << '\n';
                    const float offset = player->position.z - ground(g, player->position, 0, 400);
                    g.actors_.set_position(g.player_, shooter + Vec3{0, 0, offset});
                }
                if (phase == blasting) begin_blast(g);
            }
        } else if (phase == shooting) aim_and_fire(g, input, since);
        else if (phase == blasting && since >= 5000) phase = finished;
        if (phase == finished && !done) { done = true; std::cerr << "RV done\n"; if (timing) summary(g); }
    }
    static bool corpses_down(Game& g) {
        if (g.actors_.find(bot)->combat_state != 5) return false;
        for (const auto other : others) if (g.actors_.find(other)->combat_state != 5) return false;
        return true;
    }
    // RV_EXTRA=dx,dy;dx,dy;... : the nearest other enemies stand at these offsets from the site.
    static void stage_others(Game& g, float offset) {
        const char* text = std::getenv("RV_EXTRA");
        if (!text) return;
        std::stringstream list(text);
        std::string item;
        while (std::getline(list, item, ';')) {
            Vec3 spot{};
            if (std::sscanf(item.c_str(), "%f,%f", &spot.x, &spot.y) != 2) throw std::runtime_error("Bad RV_EXTRA item");
            spot = site + spot;
            if (const float h = ground(g, spot, 60, 300); !std::isnan(h)) spot.z = h;
            std::uint32_t chosen = 0;
            float best = 1e30f;
            for (const auto& e : g.entities_) {
                if (!e.alive || e.kind != 1 || e.handle == g.player_ || e.handle == bot ||
                    std::find(others.begin(), others.end(), e.handle) != others.end()) continue;
                const auto* a = g.actors_.find(e.handle);
                if (a && a->alive && a->combat_state == 0 && length(a->position - spot) < best) { best = length(a->position - spot); chosen = e.handle; }
            }
            if (!chosen) throw std::runtime_error("Not enough living enemies for RV_EXTRA");
            g.actors_.set_position(chosen, spot + Vec3{0, 0, offset});
            others.push_back(chosen);
        }
    }
    // Wall-clock time of each whole frame (update, render, present), grouped by what the corpses do.
    static void measure(Game& g) {
        const auto now = std::chrono::steady_clock::now();
        const double ms = last_frame.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(now - last_frame).count() : 0;
        last_frame = now;
        const bool saved = captured; // A frame that saved a screenshot is not timed.
        captured = false;
        if (!ms || saved || phase == waiting || phase == finished) return;
        std::string label;
        if (phase == placed) label = "standing";
        else if (!corpses_down(g)) label = "dying clip";
        else if (g.ragdolls_ && g.ragdolls_->stats().awake) label = "simulating " + std::to_string(g.ragdolls_->stats().awake);
        else label = "at rest";
        frame_ms[label].push_back(ms);
        last_label = label;
        if (g.ragdolls_) step_ms[label].push_back(g.ragdolls_->stats().last_step_ms);
    }
    static void summary(Game& g) {
        for (auto& [label, values] : frame_ms) {
            std::sort(values.begin(), values.end());
            double sum = 0;
            for (const double v : values) sum += v;
            const auto at = [&](double q) { return values[std::min(values.size() - 1, std::size_t(q * values.size()))]; };
            std::ostringstream out;
            out << "RV timing " << label << ": frames " << values.size() << " mean " << sum / values.size() << " ms p50 " << at(.5)
                << " p95 " << at(.95) << " p99 " << at(.99) << " max " << values.back();
            if (auto found = update_ms.find(label); found != update_ms.end() && !found->second.empty()) {
                double total = 0;
                for (const double v : found->second) total += v;
                out << " | game update mean " << total / found->second.size() << " ms";
            }
            if (auto found = step_ms.find(label); found != step_ms.end() && !found->second.empty())
                out << " | last ragdoll step max " << *std::max_element(found->second.begin(), found->second.end()) << " ms";
            std::cerr << out.str() << '\n';
        }
        std::cerr << "RV drawn at rest: frames " << rest_frames << " with changed skinned objects " << changed_frames
                  << ", skinned objects " << skinned << ", objects with culling off " << unculled
                  << ", frames where a corpse pose changed " << changed_corpses << '\n';
        if (g.ragdolls_) {
            const auto s = g.ragdolls_->stats();
            std::cerr << "RV ragdolls corpses " << s.corpses << " simulated " << s.simulated << " awake " << s.awake << " steps " << s.steps
                      << " worst step " << s.worst_step_ms << " ms props " << s.props << " level hulls " << s.level_hulls << " build " << s.level_build_ms << " ms\n";
        }
    }
    // Open ground facing the capture camera across the corpse, in line of sight of it.
    static bool pick_shooter(Game& g) {
        const Vec3 body = body_point(g);
        const float floor = ground(g, body, 40, 300);
        if (std::isnan(floor)) return false;
        const Vec3 towards = normalized(Vec3{camera.x - body.x, camera.y - body.y, 0});
        float best = -2;
        for (int i = 0; i < 24; ++i) {
            const float a = float(i) * 0.2617994f;
            const Vec3 d{std::cos(a), std::sin(a), 0};
            for (float distance : {280.f, 230.f, 180.f}) {
                const Vec3 p = Vec3{body.x, body.y, floor + 60} + d * distance;
                if (!clear(g, Vec3{body.x, body.y, floor + 60}, p)) continue;
                const float h = ground(g, p, 0, 200);
                if (std::isnan(h) || std::fabs(h - floor) > 90 || !clear(g, Vec3{p.x, p.y, h + 70}, body + Vec3{0, 0, 10})) continue;
                if (barrel) { // Keep the line of fire well away from the explosive prop.
                    const Vec3 b = g.entities_.at(barrel - 1).position, a{p.x, p.y, h + 60}, ab = body - a;
                    const float t = std::clamp(dot(b - a, ab) / dot(ab, ab), 0.f, 1.f);
                    if (length(a + ab * t - b) < 90) continue;
                }
                const float score = -dot(d, towards) * 0.7f + 0.3f * std::fabs(cross(d, towards).z);
                if (score > best) { best = score; shooter = {p.x, p.y, h}; }
                break;
            }
        }
        return best > -2;
    }
    static void begin_blast(Game& g) {
        auto& e = g.entities_.at(barrel - 1);
        if (e.kind != 0 || e.explosion_radius <= 0) throw std::runtime_error("RV_BARREL is not an explosive prop");
        if (!e.alive || e.destruction_started) throw std::runtime_error("RV_BARREL has already exploded");
        std::cerr << "RV blast " << barrel << ' ' << e.name << " radius " << e.explosion_radius << " corpse distance "
                  << length(body_point(g) - e.position) << '\n';
        ActorHit hit; hit.hit = true; hit.entity = barrel; hit.position = e.position;
        g.damage_entity(barrel, e.health + 1, g.player_, hit); // The player's firearm path: blow sound, then explosion.
    }
    static void angles(const Game& g, Vec3 target, float& yaw_error, float& pitch_error, float& yaw, float& pitch) {
        const auto& f0 = g.camera_.frame0;
        const Vec3 forward{-f0[8], -f0[9], -f0[10]};
        const Vec3 v = normalized(target - at(f0));
        yaw = std::atan2(forward.y, forward.x) * 57.29578f;
        pitch = std::asin(std::clamp(forward.z, -1.f, 1.f)) * 57.29578f;
        float e = std::atan2(v.y, v.x) * 57.29578f - yaw;
        while (e > 180) e -= 360;
        while (e < -180) e += 360;
        yaw_error = e;
        pitch_error = std::asin(std::clamp(v.z, -1.f, 1.f)) * 57.29578f - pitch;
    }
    // Turns the player's view towards `target` through the real mouse path; true when it is on it.
    static bool aim(Game& g, GameInput& input, Vec3 target) {
        float ye, pe, yaw, pitch;
        angles(g, target, ye, pe, yaw, pitch);
        if (aim_step == 0) { yaw0 = yaw; pitch0 = pitch; }
        if (aim_step < 10) { input.mouse_x = 20; input.mouse_y = 20; ++aim_step; return false; }
        if (aim_step < 30) { ++aim_step; return false; }
        if (aim_step == 30) {
            float dy = yaw - yaw0; while (dy > 180) dy -= 360; while (dy < -180) dy += 360;
            gain_x = dy / 200; gain_y = (pitch - pitch0) / 200;
            std::cerr << "RV mouse gain " << gain_x << ' ' << gain_y << " deg/unit\n";
            ++aim_step;
        }
        if (std::fabs(ye) < .4f && std::fabs(pe) < .4f) return true;
        if (std::fabs(gain_x) > 1e-4f) input.mouse_x = std::clamp(ye / gain_x * .25f, -40.f, 40.f);
        if (std::fabs(gain_y) > 1e-4f) input.mouse_y = std::clamp(pe / gain_y * .25f, -40.f, 40.f);
        ++aim_step;
        return false;
    }
    static void aim_and_fire(Game& g, GameInput& input, std::uint32_t since) {
        const Vec3 target = body_point(g);
        float ye, pe, yaw, pitch;
        angles(g, target, ye, pe, yaw, pitch);
        // Calibrate the real mouse path: a fixed push, then let the 10-sample smoothing settle.
        if (aim_step == 0) { yaw0 = yaw; pitch0 = pitch; }
        if (aim_step < 10) { input.mouse_x = 20; input.mouse_y = 20; ++aim_step; return; }
        if (aim_step < 30) { ++aim_step; return; }
        if (aim_step == 30) {
            float dy = yaw - yaw0; while (dy > 180) dy -= 360; while (dy < -180) dy += 360;
            gain_x = dy / 200; gain_y = (pitch - pitch0) / 200;
            std::cerr << "RV mouse gain " << gain_x << ' ' << gain_y << " deg/unit\n";
            ++aim_step;
        }
        const bool aimed = std::fabs(ye) < .4f && std::fabs(pe) < .4f;
        if (!aimed) {
            if (std::fabs(gain_x) > 1e-4f) input.mouse_x = std::clamp(ye / gain_x * .25f, -40.f, 40.f);
            if (std::fabs(gain_y) > 1e-4f) input.mouse_y = std::clamp(pe / gain_y * .25f, -40.f, 40.f);
        }
        if (aimed && fired < 3 && (frame & 3) == 0) {
            input.fire = true;
            ++fired;
            report(g, "fire");
            std::cerr << "RV fire " << fired << " aim error " << ye << ' ' << pe << '\n';
        }
        if ((fired >= 3 && since >= 9000) || since >= 15000) {
            if (fired < 3) std::cerr << "RV aim failed: error " << ye << ' ' << pe << '\n';
            phase = barrel ? blasting : finished;
            phase_tick = g.game_tick_;
            if (phase == blasting) begin_blast(g);
        }
    }
    // At rest nothing drawn should change: count frames where any skinned object's bones,
    // transform or lighting origin differ from the previous frame (RT and caches key on them).
    static inline std::uint64_t previous_hash = 0, previous_corpses = 0, changed_corpses = 0, rest_frames = 0, changed_frames = 0, unculled = 0, skinned = 0;
    static void watch(Game& g, const RenderScene& scene) {
        if (!timing || phase != dying || !rest_tick || g.game_tick_ - rest_tick < 500) return;
        std::uint64_t h = 1469598103934665603ull;
        const auto mix = [&](const void* data, std::size_t size) {
            for (std::size_t i = 0; i < size; ++i) h = (h ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
        };
        std::uint64_t culled_off = 0, bodies = 0;
        for (const auto& o : scene.objects) {
            if (!o.culling_enabled) ++culled_off;
            if (o.bones.empty()) continue;
            ++bodies;
            mix(o.transform.data(), sizeof o.transform);
            mix(o.bones.data(), o.bones.size_bytes());
            if (o.lighting_origin) mix(&*o.lighting_origin, sizeof(Vec3));
            if (o.culling_transform) mix(o.culling_transform->data(), sizeof(Matrix));
        }
        std::uint64_t c = 1469598103934665603ull;
        std::vector<std::uint32_t> all{bot};
        all.insert(all.end(), others.begin(), others.end());
        for (const auto handle : all) {
            const auto& e = g.entities_[handle - 1];
            const auto put = [&](const void* data, std::size_t size) {
                for (std::size_t i = 0; i < size; ++i) c = (c ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
            };
            if (e.ragdoll.state == State::active) {
                put(e.ragdoll.pose.data(), e.ragdoll.pose.size() * sizeof(Matrix));
                put(e.ragdoll.world.data(), sizeof(Matrix)); put(e.ragdoll.owner.data(), sizeof(Matrix));
            } else for (const auto& part : e.model.parts) put(part.pose.data(), part.pose.size() * sizeof(Matrix));
        }
        if (rest_frames++) { if (h != previous_hash) ++changed_frames; if (c != previous_corpses) ++changed_corpses; }
        previous_hash = h; previous_corpses = c; unculled = culled_off; skinned = bodies;
    }
    static void view_of(Game& g, RenderScene& scene) {
        if (timing && !last_label.empty() && steered.time_since_epoch().count())
            update_ms[last_label].push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - steered).count());
        capture = false;
        watch(g, scene);
        if (!start_tick) return;
        if (std::getenv("RV_LOOK_ONLY")) { capture = frame % every == 0 && frame > 60; if (capture) report(g, "look"); return; }
        if (scan) {
            if (g.game_tick_ - start_tick < 1000) return;
            if (views.empty() && view == 0) { survey(g); if (views.empty()) { done = true; return; } }
            if (view >= views.size() * 2) { done = true; return; }
            set_camera(scene.camera, views[view / 2].first, views[view / 2].second);
            capture = (view & 1) == 1; // Show the first frame of each view once before saving it.
            if (capture) std::cerr << "RV frame view " << view / 2 << '\n';
            ++view;
            return;
        }
        if (phase == waiting) return;
        if (follow && bot) {
            // Keep the body centred: a smoothed pelvis, seen from a fixed offset. The camera
            // stops once the body has come to rest, so shots and blasts move it against still ground.
            const Vec3 body = body_point(g);
            if (phase == placed) followed = body;
            else if (phase == dying && !rest_tick) followed = followed + (body - followed) * .2f;
            set_camera(scene.camera, followed + follow_offset, followed);
        } else set_camera(scene.camera, camera, look);
        // RV_WINDOW=from,to: every frame from `from` to `to` ms after the kill, otherwise every RV_EVERY-th.
        static int window_from = -1, window_to = -1;
        if (window_from < 0) {
            window_from = 0;
            if (const char* w = std::getenv("RV_WINDOW")) std::sscanf(w, "%d,%d", &window_from, &window_to);
        }
        const int after = kill_tick ? int(g.game_tick_ - kill_tick) : -1;
        const bool dense = window_to > 0 && after >= window_from && after <= window_to;
        if (frame % every == 0 || (phase == placed && !hitting) || dense) {
            capture = captured = true;
            report(g, phase == placed ? "placed" : phase == dying ? (rest_tick ? "rest" : "dying") :
                      phase == shooting ? "shooting" : phase == blasting ? "blast" : "end");
        }
    }
};
}
"""


def build(build_dir, scratch):
    main = Path(__file__).resolve().parents[1] / "src/game_main.cpp"
    source = main.read_text()
    swaps = [
        # Prefix only: the right-hand side differs between versions (the live-settings script adds a fixed step).
        ("const double elapsed = ", "const double elapsed = pusu::RagdollViewProbe::fixed_step ? 1.0/30 : "),
        ("game.update(simulation_step, input);",
         "pusu::RagdollViewProbe::steer(game, input);\n        game.update(simulation_step, input);"),
        ("const auto scene = game.frame();",
         "auto scene = game.frame();\n        pusu::RagdollViewProbe::view_of(game, scene);\n"
         "        if (pusu::RagdollViewProbe::done) break;\n"
         "        if (pusu::RagdollViewProbe::capture) capture_screen = true;"),
    ]
    for old, new in swaps:
        if source.count(old) != 1:
            raise RuntimeError(f"Review the game loop before probing ragdolls: {old}")
        source = source.replace(old, new)
    driver = scratch / "probe.cpp"
    driver.write_text(HEADER + source)
    commands = subprocess.check_output(["ninja", "-t", "commands", "pusu-game"], cwd=build_dir, text=True)
    rows = [shlex.split(line) for line in commands.splitlines()]
    compile_args, = [row for row in rows if "-c" in row and str(main) in row]
    obj = compile_args[compile_args.index("-o") + 1]
    probe_obj = scratch / "probe.o"
    subprocess.run(compile_args[:compile_args.index("-MD")] + ["-fno-access-control", "-c", driver, "-o", probe_obj],
                   cwd=build_dir, check=True)
    link, = [row for row in rows if obj in row and "bin/pusu-game" in row]
    if link[:2] != [":", "&&"] or link[-2:] != ["&&", ":"]:
        raise RuntimeError("Unsupported Ninja link command")
    binary = scratch / "bin/probe"
    binary.parent.mkdir(exist_ok=True)
    if not (scratch / "lib").exists():
        (scratch / "lib").symlink_to(build_dir / "lib", target_is_directory=True)
    link = [arg.replace(r"\$ORIGIN", "$ORIGIN") for arg in link[2:-2] if not arg.startswith("-Wl,--dependency-file=")]
    link[link.index(obj)] = probe_obj
    link[link.index("bin/pusu-game")] = binary
    subprocess.run(link, cwd=build_dir, check=True)
    return binary


def run(binary, data, out, chapter, preset, width, height, env_extra):
    out.mkdir(parents=True)
    settings = out / "settings.ini"
    settings.write_text(PRESETS[preset] + f"width={width}\nheight={height}\nvsync=0\nfullscreen=0\n")
    env = dict(os.environ, TMPDIR=str(out), XDG_DATA_HOME=str(out), XDG_CONFIG_HOME=str(out),
               XDG_CACHE_HOME=str(out), SDL_AUDIODRIVER="dummy", **env_extra)
    env.setdefault("PUSU_RAGDOLL_LOG", "1")
    if "RV_TIMING" in env_extra and "vulkan" in PRESETS[preset]:
        env["PUSU_GPU_CSV"] = str(out / "gpu.csv")  # Per-frame CPU and GPU stage times.
    log = out / "game.log"
    with log.open("w") as stream:
        subprocess.run([binary, "--data", data, "--chapter", chapter, "--settings", settings],
                       env=env, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=600)
    text = log.read_text(errors="replace").splitlines()
    frames, state = [], ""
    for line in text:
        if line.startswith("RV frame"):
            state = line
        match = re.match(r'Screenshot: "?([^"]+)"?$', line)
        if match:
            path = Path(match.group(1))
            target = out / f"frame-{len(frames):04d}.png"
            path.replace(target)
            frames.append({"png": target.name, "state": state})
    (out / "frames.json").write_text(json.dumps(frames, indent=1) + "\n")
    return frames, [line for line in text if line.startswith(("RV ", "Ragdoll"))]


def sheet(out, frames, columns=6, count=24):
    from PIL import Image, ImageDraw
    if not frames:
        return
    step = max(1, -(-len(frames) // count))
    chosen = frames[::step][:count - 1] + [frames[-1]]
    first = Image.open(out / chosen[0]["png"])
    w, h = first.size[0] // 3, first.size[1] // 3
    rows = (len(chosen) + columns - 1) // columns
    canvas = Image.new("RGB", (w * columns, h * rows))
    for i, f in enumerate(chosen):
        image = Image.open(out / f["png"]).convert("RGB").resize((w, h))
        draw = ImageDraw.Draw(image)
        label = re.search(r"tick (\d+) phase (\w+)", f["state"] or "")
        draw.text((4, 4), f"{f['png'][6:10]} " + (f"{label.group(1)} {label.group(2)}" if label else ""), fill=(255, 255, 0))
        canvas.paste(image, ((i % columns) * w, (i // columns) * h))
    canvas.save(out / "sheet.png")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build", type=Path)
    parser.add_argument("data", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--chapter", required=True)
    parser.add_argument("--preset", action="append", choices=sorted(PRESETS), help="repeatable; default vulkan")
    parser.add_argument("--scan", action="store_true")
    parser.add_argument("--site", help="x,y,z ground point where the enemy dies")
    parser.add_argument("--camera", help="x,y,z camera position (default: free side view)")
    parser.add_argument("--look", help="x,y,z camera target (default: 20 units above the site)")
    parser.add_argument("--shooter", help="x,y,z ground point the player shoots the corpse from")
    parser.add_argument("--shot", action="store_true", help="shoot the corpse from an automatic --shooter spot")
    parser.add_argument("--barrel", type=int, help="explosive prop entity handle to blow up after the shots")
    parser.add_argument("--extra", help="dx,dy;dx,dy;...: more enemies at these offsets from the site die with the first")
    parser.add_argument("--timing", action="store_true",
                        help="real-time clock; report wall-clock frame times while dying, simulating and at rest")
    parser.add_argument("--rest-ms", type=int, default=1000, help="how long to keep running once every body rests")
    parser.add_argument("--follow", help="dx,dy,dz: camera follows the body from this offset (overrides --camera)")
    parser.add_argument("--profile", help="scan: x0,y0,x1,y1,z ground heights along a line")
    parser.add_argument("--yaw", help="turn the enemy by this many degrees before it dies (script rotation)")
    parser.add_argument("--every", type=int, default=2, help="capture every Nth 1/30 s frame")
    parser.add_argument("--region", type=int, help="hit region before the kill (9: the frontal dying clips)")
    parser.add_argument("--hit", help="bone the player's gun aims at while the enemy dies ('none': same staging, no rounds)")
    parser.add_argument("--hit-at", type=int, default=500, help="ms after the kill of the first round")
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--blast-at", type=int, help="ms after the kill when --barrel blows up")
    parser.add_argument("--window", help="from,to: capture every frame this many ms after the kill")
    parser.add_argument("--seed", type=int, help="random state before the kill (picks the dying clip)")
    parser.add_argument("--size", default="1280x720")
    parser.add_argument("--load", help="load this save (.psv) before staging")
    parser.add_argument("--look-only", action="store_true", help="after --load, capture the game's own camera only")
    parser.add_argument("--build-only", action="store_true", help="compile the probe into OUTPUT/probe and stop")
    parser.add_argument("--binary", type=Path, help="reuse a probe compiled with --build-only")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(mode=0o700, parents=True, exist_ok=args.build_only)
    width, height = map(int, args.size.split("x"))
    extra = {"RV_EVERY": str(args.every)}
    if args.scan: extra["RV_SCAN"] = "1"
    for key in ("site", "camera", "look", "shooter", "yaw", "profile", "follow"):
        if getattr(args, key): extra["RV_" + key.upper()] = getattr(args, key)
    if args.shooter or args.shot: extra["RV_SHOT"] = "1"
    if args.barrel: extra["RV_BARREL"] = str(args.barrel)
    if args.extra: extra["RV_EXTRA"] = args.extra
    if args.region is not None: extra["RV_REGION"] = str(args.region)
    if args.window: extra["RV_WINDOW"] = args.window
    if args.hit:
        extra.update(RV_HIT=args.hit, RV_HIT_AT=str(args.hit_at), RV_ROUNDS=str(args.rounds))
        if args.blast_at is not None: extra["RV_BLAST_AT"] = str(args.blast_at)
    if args.seed is not None: extra["RV_SEED"] = str(args.seed)
    if args.load: extra["RV_LOAD"] = str(Path(args.load).resolve())
    if args.look_only: extra["RV_LOOK_ONLY"] = "1"
    if args.timing: extra.update(RV_TIMING="1", RV_REALTIME="1")
    extra["RV_REST_MS"] = str(args.rest_ms)
    if args.binary:
        binary = args.binary.resolve()
    else:
        scratch = out / "probe" if args.build_only else Path(tempfile.mkdtemp(dir=out, prefix="probe."))
        scratch.mkdir(exist_ok=True)
        binary = build(args.build.resolve(), scratch)
        if args.build_only:
            print(binary)
            raise SystemExit(0)
    report = {}
    for preset in args.preset or ["vulkan"]:
        frames, lines = run(binary, args.data.resolve(), out / preset, args.chapter, preset, width, height, extra)
        sheet(out / preset, frames)
        report[preset] = {"frames": len(frames), "log": lines}
        print(f"{preset}: {len(frames)} frames")
        print("\n".join(line for line in lines if not line.startswith("RV frame"))[:6000])
    (out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
