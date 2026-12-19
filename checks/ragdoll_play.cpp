// Headless real-play ragdoll probe on imported data. Enemies stay where the game
// put them, with their AI running; the player shoots them with a real weapon
// through the real aiming (mouse) and firing path, at a chosen frame pacing.
// With PUSU_RAGDOLL_LOG=3 the ragdoll world writes every physics step of every
// body; checks/ragdoll_play.py runs it over many deaths and splits the launches by cause.
//
//   check_ragdoll_play ROOT SOURCE --sites
//       every living enemy: spawn, where its AI walks in 20 s, and the steepest
//       ground within 150 units of that path
//   check_ragdoll_play ROOT SOURCE --kill [options] [handle ...]
//       kills each listed enemy (default: all), each from the same snapshot
//
// SOURCE is a chapter (1-14 or a level ID) or a .psv save file.
// Options: --rate 60|240|fg  --weapon cz75|magnum|uzi|ak101|m4|baba
//          --aim head|chest|legs  --after N (rounds into the dying body)
//          --from any|below|above  --dir K (vantage choice)
//          --when now|running|steep  --delay MS (AI runs this long first)
//   check_ragdoll_play ROOT SOURCE --fight [--seconds S] [--approach D] [--weapon own|...] [--aim ...] [--after N]
//       the player fights from where SOURCE left it: turns to the nearest enemy in sight, walks
//       up to D units and shoots, then N rounds into the dying body; every death is followed to rest
//
// Runs with dummy video and audio; no GPU, no window.
#include <span>
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"
#include "ragdoll.hpp"
#include "scene_math.hpp"

#include <SDL.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <utility>
#include <string>
#include <vector>

namespace pusu {
struct RagdollPlayProbe {
    using State = Game::Entity::Ragdoll::State;

    struct Options {
        std::string rate = "60", aim = "chest", from = "any", when = "now";
        WeaponKind weapon = WeaponKind::magnum;
        int after = 2, dir = 0, delay = 1500;
        // --expect fall,MIN,MAX,REACH: the drawn pelvis must end MIN..MAX units below where the
        // enemy died and at most REACH from it sideways (it fell off or down the steps and landed).
        // --expect stay,TRAVEL: it must end within TRAVEL of where he died.
        // Either way: a kill happens, the pelvis never rises more than `max_rise` above where
        // he died, the body comes to rest within `rest_ms` and the pelvis and head do not end
        // inside a solid brush.
        std::string expect;
        float expect_min = 0, expect_max = 0, expect_reach = 0;
        float max_rise = 30, rest_ms = 10000;
        bool failed = false;
        bool keep_weapon = false; // --weapon own: the weapon the save holds.
        std::optional<Vec3> start; // --at
        bool walk = false;         // --walk
        float hitch = 0;           // --hitch MS
        float cease = 0;           // --cease MS
        std::vector<Vec3> route;   // --route x,y;x,y;...
        std::string substitute;    // --substitute NAME
        bool reload = false;       // --reload
        std::optional<Vec3> push;  // --push x,y: shoot from the side that pushes the body towards x,y
        // --spots FILE: lines "handle x y z px py": that enemy is moved to x,y,z first ("-" keeps
        // it where it stands) and shot from the side that pushes it towards px,py.
        std::map<std::uint32_t, std::pair<std::optional<Vec3>, Vec3>> spots;
        bool enable = false;       // --enable: show and enable the enemy first (as its trigger would)
        bool still = false;        // --still: its AI stays off, so it stands where it was put until shot
        std::vector<std::uint32_t> bots;
    };

    // Frame pacing: fixed 60 or 240 Hz, or the owner's frame generation at 240 Hz
    // (real frames about half the display rate, uneven, with occasional hitches).
    struct Pace {
        std::string mode;
        std::uint32_t seed = 12345;
        float next() {
            if (mode == "240") return 1.f / 240;
            if (mode == "fg") {
                seed = seed * 1664525u + 1013904223u;
                const float r = float(seed >> 8) / float(1u << 24);
                seed = seed * 1664525u + 1013904223u;
                if ((seed >> 24) < 4) return .025f + .02f * r; // About one frame in 64 hitches.
                return .0069f + .0071f * r;                   // 7..14 ms.
            }
            return 1.f / 60;
        }
    };

    static float ground(Game& g, Vec3 p, float up, float down, Vec3* normal = nullptr) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        if (!t.hit || t.fraction <= 0) return NAN;
        if (normal) *normal = t.normal;
        return t.end.z;
    }
    static float slope_below(Game& g, Vec3 p) {
        Vec3 n{};
        if (std::isnan(ground(g, p, 10, 300, &n)) || n.z <= 0) return NAN;
        return std::acos(std::clamp(n.z, -1.f, 1.f)) * 57.2958f;
    }
    // Steepest walkable-height ground within `radius` of `c` (same height band as c's feet).
    static float steepest(Game& g, Vec3 c, float radius, Vec3* where = nullptr) {
        float best = 0;
        const float feet = ground(g, c, 10, 300);
        if (std::isnan(feet)) return NAN;
        for (float y = -radius; y <= radius; y += 16)
            for (float x = -radius; x <= radius; x += 16) {
                if (x * x + y * y > radius * radius) continue;
                const Vec3 q{c.x + x, c.y + y, feet + 90};
                Vec3 n{};
                const float h = ground(g, q, 0, 260, &n);
                if (std::isnan(h) || n.z <= 0 || std::fabs(h - feet) > 140) continue;
                const float s = std::acos(std::clamp(n.z, -1.f, 1.f)) * 57.2958f;
                if (s > best && s < 75) { best = s; if (where) *where = {q.x, q.y, h}; }
            }
        return best;
    }
    static void advance(Game& g, const GameInput& input, float dt) {
        g.media_.update(dt);
        g.update(dt, input);
    }
    static Vec3 at(const Matrix& m) { return {m[12], m[13], m[14]}; }
    static bool bone(Game& g, std::uint32_t bot, const char* name, Vec3& out) {
        const auto& e = g.entities_[bot - 1];
        for (std::size_t p = 0; p != e.model.parts.size(); ++p) {
            const auto& part = e.model.parts[p];
            if (!part.mesh || part.pose.size() != part.mesh->bones.size() || part.pose.empty()) continue;
            for (std::size_t b = 0; b != part.mesh->bones.size(); ++b) {
                if (part.mesh->bones[b].name != name) continue;
                if (e.ragdoll.state == State::active && e.ragdoll.part == p) out = transform_point(multiply(e.ragdoll.world, e.ragdoll.pose[b]), {});
                else out = transform_point(multiply(g.actors_.frame(bot, 1), part.pose[b]), {});
                return true;
            }
        }
        return false;
    }
    static bool clear(Game& g, Vec3 a, Vec3 b) { return !g.collision_->trace(a, b, Bounds{}, 0x200).hit; }

    static void arm(Game& g, WeaponKind kind) {
        auto* p = g.actors_.player();
        const std::size_t slot = kind == WeaponKind::cz75 || kind == WeaponKind::magnum ? 0 : 1;
        p->weapon_slots[slot] = kind;
        auto& w = p->weapons[std::size_t(kind)];
        w.kind = kind; w.owned = true; w.magazine = 6; w.reload_remaining = 0;
        for (auto& a : p->ammunition) a = 999;
        p->selected_slot = std::uint8_t(slot);
        p->weapon = kind;
        p->no_weapon = false;
    }

    // Mouse aim through the game's own mouse path (poll smoothing, sensitivity, camera).
    struct Aim {
        float gain_x = 0, gain_y = 0, yaw0 = 0, pitch0 = 0;
        int step = 0;
        std::uint32_t started = 0;
        static void angles(const Game& g, Vec3 target, float& ye, float& pe, float& yaw, float& pitch) {
            const auto& f0 = g.camera_.frame0;
            const Vec3 forward{-f0[8], -f0[9], -f0[10]};
            const Vec3 v = normalized(target - at(f0));
            yaw = std::atan2(forward.y, forward.x) * 57.29578f;
            pitch = std::asin(std::clamp(forward.z, -1.f, 1.f)) * 57.29578f;
            float e = std::atan2(v.y, v.x) * 57.29578f - yaw;
            while (e > 180) e -= 360;
            while (e < -180) e += 360;
            ye = e;
            pe = std::asin(std::clamp(v.z, -1.f, 1.f)) * 57.29578f - pitch;
        }
        // Calibrates once (300 ms of a fixed push, 500 ms settle), then steers; true when on target.
        bool update(Game& g, GameInput& input, Vec3 target, float tolerance, float dt) {
            float ye, pe, yaw, pitch;
            angles(g, target, ye, pe, yaw, pitch);
            if (step == 0) { yaw0 = yaw; pitch0 = pitch; started = g.game_tick_; step = 1; }
            const std::uint32_t since = g.game_tick_ - started;
            if (step == 1) {
                if (since < 300) { input.mouse_x = 600 * dt; input.mouse_y = 600 * dt; sent_x += input.mouse_x; return false; }
                if (since < 800) return false;
                float dy = yaw - yaw0; while (dy > 180) dy -= 360; while (dy < -180) dy += 360;
                gain_x = dy / sent_x; gain_y = (pitch - pitch0) / sent_x;
                step = 2;
            }
            if (std::fabs(ye) < tolerance && std::fabs(pe) < tolerance) return true;
            // About a quarter of the error per 1/60 s, frame rate independent.
            const float share = std::min(1.f, 15 * dt);
            if (std::fabs(gain_x) > 1e-5f) input.mouse_x = std::clamp(ye / gain_x * share, -60.f, 60.f);
            if (std::fabs(gain_y) > 1e-5f) input.mouse_y = std::clamp(pe / gain_y * share, -60.f, 60.f);
            return false;
        }
        float sent_x = 0;
    };

    static void sites(Game& g, const std::string& source) {
        if (const auto* p = g.actors_.player())
            std::printf("player %s at %.0f,%.0f,%.0f weapons %d %d selected %d ammunition %d %d %d %d %d\n", source.c_str(), p->position.x,
                        p->position.y, p->position.z, int(p->weapon_slots[0]),
                        int(p->weapon_slots[1]), int(p->selected_slot), p->ammunition[0], p->ammunition[1], p->ammunition[2],
                        p->ammunition[3], p->ammunition[4]);
        if (std::getenv("RAGDOLL_PROPS"))
            for (const auto& e : g.entities_)
                if (e.alive && e.kind == 0) std::printf("entity %u %s at %.0f,%.0f,%.0f radius %.0f health %.0f\n", e.handle, e.name.c_str(), e.position.x, e.position.y, e.position.z, e.explosion_radius, e.health);
        std::vector<std::uint32_t> bots;
        for (const auto& e : g.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
            if (a && a->alive && a->combat_state == 0) bots.push_back(e.handle);
        }
        std::vector<std::vector<Vec3>> path(bots.size());
        for (std::size_t i = 0; i != bots.size(); ++i) path[i].push_back(g.actors_.find(bots[i])->position);
        const float health = g.actors_.player()->health;
        // The AI walks its patrol for 20 s while the player stands still.
        for (int f = 0; f != 20 * 60; ++f) {
            g.actors_.player()->health = health;
            advance(g, {}, 1.f / 60);
            if (f % 15) continue;
            for (std::size_t i = 0; i != bots.size(); ++i)
                if (const auto* a = g.actors_.find(bots[i]); a && a->alive && length(a->position - path[i].back()) > 24) path[i].push_back(a->position);
        }
        for (std::size_t i = 0; i != bots.size(); ++i) {
            float best = 0, extent = 0;
            Vec3 where{}, from{};
            for (const auto& p : path[i]) {
                extent = std::max(extent, length(p - path[i].front()));
                Vec3 w{};
                const float s = steepest(g, p, 150, &w);
                if (!std::isnan(s) && s > best) { best = s; where = w; from = p; }
            }
            const Vec3 s = path[i].front();
            std::printf("site %s bot %u %s spawn %.0f,%.0f,%.0f under %.0f path %zu points extent %.0f steepest150 %.0f at %.0f,%.0f,%.0f near %.0f,%.0f,%.0f\n",
                        source.c_str(), bots[i], g.entities_[bots[i] - 1].name.c_str(), s.x, s.y, s.z, slope_below(g, s), path[i].size(),
                        extent, best, where.x, where.y, where.z, from.x, from.y, from.z);
        }
    }

    // --edges: every enemy (enabled or not) and the drops near it: the steepest ground within
    // 200 units (stair ramps) and, per eighth of the compass, the nearest lip within 320 units
    // past which the ground falls at least 90 units (scaffolds, balconies, wall tops, roofs).
    // "edge" is a standing spot 20 units back from the lip, "back" one 100 units back.
    static void edges(Game& g, const std::string& source) {
        for (const auto& e : g.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
            if (!a || !a->alive || e.name.find("_anim_demo") != std::string::npos) continue;
            const Vec3 c = a->position;
            const float floor = ground(g, c, 10, 300);
            if (std::isnan(floor)) continue;
            Vec3 ramp_at{}, down{};
            const float ramp = steepest(g, c, 200, &ramp_at);
            if (ramp > 0) { ground(g, {ramp_at.x, ramp_at.y, ramp_at.z + 10}, 0, 40, &down); down = normalized(Vec3{down.x, down.y, 0}); }
            std::printf("enemy %s bot %u %s at %.0f,%.0f,%.0f floor %.0f ai %d visible %d ramp200 %.0f at %.0f,%.0f,%.0f down %.2f,%.2f\n", source.c_str(), e.handle,
                        e.name.c_str(), c.x, c.y, c.z, floor, int(a->ai.enabled), int(e.visible), ramp, ramp_at.x, ramp_at.y, ramp_at.z, down.x, down.y);
            struct Lip { float distance = 1e9f; Vec3 at{}, out{}; float drop = 0; };
            std::array<Lip, 8> best{};
            const auto drop_at = [&](Vec3 q, float top) { const float h = ground(g, {q.x, q.y, top + 60}, 0, 900); return std::isnan(h) ? 900.f : top - h; };
            for (float y = -320; y <= 320; y += 16)
                for (float x = -320; x <= 320; x += 16) {
                    const float r = std::hypot(x, y);
                    if (r > 320) continue;
                    const Vec3 q{c.x + x, c.y + y, floor};
                    const float h = ground(g, {q.x, q.y, floor + 60}, 0, 120);
                    if (std::isnan(h) || std::fabs(h - floor) > 40) continue;
                    // Standing room here (the hull fits) and the enemy could walk here.
                    if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, Bounds{{-14, -14, -40}, {14, 14, 40}}, 0x200).hit) continue;
                    if (!clear(g, {c.x, c.y, floor + 40}, {q.x, q.y, h + 40})) continue;
                    for (int k = 0; k != 8; ++k) {
                        const float t = float(k) * 0.7853982f;
                        const Vec3 u{std::cos(t), std::sin(t), 0};
                        if (drop_at(q + u * 32.f, h) < 90) continue;
                        // The lip: last point along u that still has this floor.
                        float lo = 0, hi = 32;
                        for (int i = 0; i != 6; ++i) { const float m = (lo + hi) * .5f; (drop_at(q + u * m, h) < 20 ? lo : hi) = m; }
                        const Vec3 lip = q + u * lo;
                        const float d = std::hypot(lip.x - c.x, lip.y - c.y);
                        const int sector = int(std::floor((std::atan2(lip.y - c.y, lip.x - c.x) + 3.1415927f) / 0.7853982f)) & 7;
                        if (d < best[sector].distance) best[sector] = {d, {lip.x, lip.y, h}, u, drop_at(q + u * 48.f, h)};
                    }
                }
            for (const auto& l : best) {
                if (l.distance > 1e8f) continue;
                const Vec3 edge = l.at - l.out * 20.f, back = l.at - l.out * 100.f;
                const float he = ground(g, {edge.x, edge.y, l.at.z + 60}, 0, 120), hb = ground(g, {back.x, back.y, l.at.z + 60}, 0, 120);
                std::printf("lip %s bot %u %s at %.0f,%.0f,%.0f out %.2f,%.2f drop %.0f distance %.0f edge %.0f,%.0f,%.0f back %.0f,%.0f,%.0f\n", source.c_str(),
                            e.handle, e.name.c_str(), l.at.x, l.at.y, l.at.z, l.out.x, l.out.y, l.drop, l.distance, edge.x, edge.y, std::isnan(he) ? NAN : he,
                            back.x, back.y, std::isnan(hb) ? NAN : hb);
            }
        }
    }

    // True when `p` lies more than 4 units inside a solid brush the mover collides with
    // (contents bit 1, mask 0x200) that does not also hold `standing` (the open volumes some
    // maps wrap whole rooms in).
    static bool inside_solid(Game& g, Vec3 p, Vec3 standing) {
        const auto& L = *g.level_;
        for (std::uint32_t b = 0; b != L.brushes.size(); ++b) {
            if (!(L.shaders[L.brushes[b].shader].contents & 1u) || !(g.collision_->brush_trace_mask(b) & 0x200u)) continue;
            const auto in = [&](Vec3 q, float margin) {
                for (std::uint32_t s = 0; s != L.brushes[b].side_count; ++s) {
                    const auto& plane = L.planes[L.brush_sides[L.brushes[b].first_side + s].plane];
                    if (dot(plane.normal, q) - plane.distance > -margin) return false;
                }
                return true;
            };
            if (in(p, 4) && !in(standing, 0)) return true;
        }
        return false;
    }

    // A place to shoot from: open, standing room, line of sight to the enemy's chest.
    static bool vantage(Game& g, Vec3 enemy, const Options& o, Vec3& out) {
        const float floor = ground(g, enemy, 10, 300);
        if (std::isnan(floor)) return false;
        const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
        struct Candidate { Vec3 p; float rise; };
        std::vector<Candidate> found;
        for (int i = 0; i != 16; ++i) {
            const float a = float(i) * 0.3926991f;
            for (float d : {380.f, 520.f, 680.f, 260.f, o.push ? 900.f : 0.f, o.push ? 160.f : 0.f}) {
                if (d == 0) continue;
                const Vec3 q{enemy.x + std::cos(a) * d, enemy.y + std::sin(a) * d, floor + 260};
                const float h = ground(g, q, 0, 600);
                if (std::isnan(h) || std::fabs(h - floor) > (o.push ? 700 : 400)) continue;
                if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, hull, 0x200).hit) continue;
                if (!clear(g, {q.x, q.y, h + 60}, {enemy.x, enemy.y, floor + 60})) continue;
                found.push_back({{q.x, q.y, h}, h - floor});
                break;
            }
        }
        if (o.from == "below") std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.rise < b.rise; });
        if (o.from == "above") std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.rise > b.rise; });
        if (o.push) {
            // Most nearly behind the enemy as seen from the point the round should push it to.
            const Vec3 want = normalized(Vec3{o.push->x - enemy.x, o.push->y - enemy.y, 0});
            const auto score = [&](const Candidate& c) { return dot(normalized(Vec3{enemy.x - c.p.x, enemy.y - c.p.y, 0}), want); };
            std::stable_sort(found.begin(), found.end(), [&](auto& a, auto& b) { return score(a) > score(b); });
        }
        if (found.empty()) return false;
        out = found[std::size_t(o.dir) % found.size()].p;
        return true;
    }

    // --substitute NAME: what is drawn for an enemy whose on_dead script swaps it for NAME_anim_demo.
    // Ragdolls on: died away from the demo (over 150 units), its own body must be drawn and the
    // demo not; died on its post, the demo (the authored fall) and not the body. Ragdolls off:
    // always the demo (the original).
    static void substitution(Game& g, Options& o) {
        if (o.substitute.empty()) return;
        const Game::Entity* body = nullptr;
        const Game::Entity* demo = nullptr;
        for (const auto& e : g.entities_) {
            if (!e.alive || e.kind != 1) continue;
            if (e.name == o.substitute) body = &e;
            if (e.name == o.substitute + "_anim_demo") demo = &e;
        }
        const auto* dead = body ? g.actors_.find(body->handle) : nullptr;
        const auto* stand = demo ? g.actors_.find(demo->handle) : nullptr;
        if (!dead || !stand || (dead->combat_state != 4 && dead->combat_state != 5)) {
            std::fprintf(stderr, "SUBSTITUTE FAILED: %s did not die\n", o.substitute.c_str());
            o.failed = true;
            return;
        }
        const auto scene = g.frame();
        const auto drawn = [&](const Game::Entity& e) {
            for (const auto& object : scene.objects) {
                if (object.bones.empty() || !object.visible) continue;
                if (e.ragdoll.state == State::active && object.bones.data() == e.ragdoll.pose.data()) return true;
                for (const auto& part : e.model.parts)
                    if (!part.pose.empty() && object.bones.data() == part.pose.data()) return true;
            }
            return false;
        };
        const float apart = length(dead->position - stand->position);
        const bool body_drawn = drawn(*body), demo_drawn = drawn(*demo);
        const bool off_post = apart > 150 && g.ragdolls_;
        Vec3 pelvis{};
        bone(g, body->handle, "Bip01 Pelvis", pelvis);
        std::fprintf(stderr, "substitute %s died %.0f from its post (%s): body drawn %d at %.0f,%.0f,%.0f (%.0f from where it died), demo drawn %d\n",
                     o.substitute.c_str(), apart, g.ragdolls_ ? "ragdolls on" : "ragdolls off", int(body_drawn), pelvis.x, pelvis.y, pelvis.z,
                     length(pelvis - dead->position), int(demo_drawn));
        const bool ok = off_post ? body_drawn && !demo_drawn && length(pelvis - dead->position) < 200 : demo_drawn && !body_drawn;
        if (!ok) {
            std::fprintf(stderr, "SUBSTITUTE FAILED: expected %s\n", off_post ? "the body where it fell and no demo" : "the authored fall only");
            o.failed = true;
        }
    }

    // Everything game logic owns, as checks/interface.cpp compares it with ragdolls on and off:
    // clock, random stream, every entity, model, animated bone and actor.
    static void write_state(Game& g, const char* path) {
        std::string out;
        const auto put = [&](const auto& value) { out.append(reinterpret_cast<const char*>(&value), sizeof value); };
        put(g.game_tick_); put(g.actors_.random_state()); put(g.events_.size()); put(g.camera_.view);
        for (const auto& e : g.entities_) {
            put(e.alive); put(e.visible); put(e.position); put(e.orientation);
            const auto model = [&](auto&& self, const Game::Entity::Model& m) -> void {
                put(m.world); put(m.visible); put(m.frustum_cull); put(m.bounds);
                for (const auto& part : m.parts) { put(part.visible); put(part.trace_mask); for (const auto& b : part.pose) put(b); }
                for (const auto& child : m.linked) self(self, child);
            };
            model(model, e.model);
            if (const auto* a = g.actors_.find(e.handle)) { put(a->position); put(a->orientation); put(a->combat_state); put(a->health); }
        }
        std::FILE* f = std::fopen(path, "wb");
        if (!f) throw std::runtime_error("RAGDOLL_STATE_OUT");
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
    }

    // RAGDOLL_PLACE=name:x,y,z moves that enemy there first (as the game's AI could have).
    static void place(Game& g) {
        const char* text = std::getenv("RAGDOLL_PLACE");
        if (!text) return;
        char name[128]{}; Vec3 p{};
        if (std::sscanf(text, "%127[^:]:%f,%f,%f", name, &p.x, &p.y, &p.z) != 4) throw std::runtime_error("RAGDOLL_PLACE name:x,y,z");
        for (const auto& e : g.entities_)
            if (e.alive && e.kind == 1 && e.name == name) { g.actors_.set_position(e.handle, p); return; }
        throw std::runtime_error("RAGDOLL_PLACE: no such enemy");
    }

    // --fight: the player stays where the save left it and fights as a player would. It turns
    // to the nearest living enemy it can see (through the real mouse path), walks towards it
    // while it is further than `approach`, and fires its own weapon until the enemy dies, then
    // `after` more rounds into the dying body. Enemies keep their AI and shoot back (the player
    // is kept alive). Every death is followed to rest; one "death" line per enemy.
    static void fight(Game& g, Options& o, const std::string& source, float seconds, float approach) {
        Pace pace{o.rate, 777u + std::uint32_t(o.dir) * 104729u};
        auto* player = g.actors_.player();
        if (o.start) {
            // --at x,y,z: the player walks in from here (stood on the ground below it).
            const float floor = ground(g, *o.start, 60, 400), offset = player->position.z - ground(g, player->position, 0, 400);
            g.actors_.set_position(g.player_, {o.start->x, o.start->y, (std::isnan(floor) ? o.start->z : floor) + (std::isnan(offset) ? 40.f : offset)});
            player = g.actors_.player();
        }
        place(g);
        // RAGDOLL_ENABLE=name: the level script's bot_enable for that enemy (as its trigger would).
        if (const char* name = std::getenv("RAGDOLL_ENABLE")) g.host_bot_enabled(name, true);
        const float health = player->health;
        const bool keep = o.keep_weapon;
        if (!keep) arm(g, o.weapon);
        else for (const auto type : player->ammunition_order) player->ammunition[type] = std::max(player->ammunition[type], 200);
        const WeaponKind weapon = keep ? player->weapon_slots[player->selected_slot] : o.weapon;
        const bool pistol = weapon == WeaponKind::cz75 || weapon == WeaponKind::magnum;
        const char* part = o.aim == "head" ? "Bip01 Head" : o.aim == "legs" ? "Bip01 L Calf" : "Bip01 Spine1";
        struct Dead { std::uint32_t bot, tick; Vec3 pelvis, hull, velocity; float slope, distance; std::string state, clip; int after;
                      std::vector<Vec3> trail; std::vector<std::uint32_t> ticks; };
        std::vector<Dead> dead;
        std::map<std::uint32_t, Vec3> last;
        Aim aim;
        std::uint32_t target = 0, begin = g.game_tick_, toggle = 0, hitch_count = 0;
        std::size_t route_at = 0;
        float hitch_next = 0;
        bool held = false;
        const auto dump = [&] {
        for (const auto& e : g.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
            if (!a) continue;
            Vec3 chest{};
            const bool has = bone(g, e.handle, "Bip01 Spine1", chest);
            Vec3 pelvis{};
            bone(g, e.handle, "Bip01 Pelvis", pelvis);
            std::fprintf(stderr, "fight-enemy %u %s alive %d state %d visible %d at %.0f,%.0f,%.0f distance %.0f sight %d ai %d ragdoll %d drawn pelvis %.0f,%.0f,%.0f (%.0f from the hull)\n", e.handle,
                         e.name.c_str(), int(a->alive), a->combat_state, int(e.visible), a->position.x, a->position.y, a->position.z,
                         length(a->position - player->position), has && clear(g, at(g.camera_.frame0), chest), int(a->ai.enabled),
                         int(e.ragdoll.state), pelvis.x, pelvis.y, pelvis.z, length(pelvis - a->position));
        }
        };
        dump();
        for (int frame = 0; g.game_tick_ - begin < std::uint32_t((seconds + 10) * 1000) && frame != 240 * 600; ++frame) {
            const float dt = hitch_next ? std::exchange(hitch_next, 0.f) : pace.next();
            if (const char* w = std::getenv("RAGDOLL_WATCH"); w && frame % 15 == 0)
                if (const auto* a = g.actors_.find(std::uint32_t(std::atoi(w))))
                    std::fprintf(stderr, "watch %u tick %u at %.0f,%.0f,%.0f state %d ai %d nav %d moving %d grounded %d anim %s\n", std::uint32_t(std::atoi(w)),
                                 g.game_tick_, a->position.x, a->position.y, a->position.z, a->combat_state, int(a->ai.enabled),
                                 a->ai.navigation_state, int(a->moving), int(a->grounded), a->animation.c_str());
            g.actors_.player()->health = health;
            const bool fighting = g.game_tick_ - begin < std::uint32_t(seconds * 1000);
            GameInput input{};
            const Vec3 eye = at(g.camera_.frame0);
            // The dying body that still wants rounds, else the nearest living enemy in sight.
            Dead* dying = nullptr;
            for (auto& d : dead) if (d.after < o.after && g.game_tick_ - d.tick < 2500) { dying = &d; break; }
            if (!dying && (!target || !g.actors_.find(target) || g.actors_.find(target)->combat_state == 4 ||
                           g.actors_.find(target)->combat_state == 5 || !g.actors_.find(target)->alive)) {
                target = 0;
                float best = 2500;
                for (const auto& e : g.entities_) {
                    const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
                    if (!a || !a->alive || a->combat_state == 4 || a->combat_state == 5 || !e.visible) continue;
                    Vec3 chest{};
                    if (!bone(g, e.handle, "Bip01 Spine1", chest) || !clear(g, eye, chest)) continue;
                    if (const float d = length(chest - eye); d < best) { best = d; target = e.handle; }
                }
            }
            bool wants = false;
            Vec3 aim_at{};
            // --cease MS: after the first death the player holds fire this long while the others keep shooting.
            const bool ceasing = o.cease > 0 && !dead.empty() && g.game_tick_ - dead.front().tick < std::uint32_t(o.cease);
            if (fighting && !ceasing && (dying ? bone(g, dying->bot, "Bip01 Spine1", aim_at) : target && bone(g, target, part, aim_at))) {
                const float distance = length(aim_at - eye);
                const float tolerance = std::max(.15f, std::atan(4.f / std::max(distance, 1.f)) * 57.3f);
                wants = aim.update(g, input, aim_at, dying ? .6f : tolerance, dt);
                if (!dying && distance > approach && aim.step == 2) input.forward_down = true;
            } else if (fighting && !dying && route_at < o.route.size()) {
                // --route: walk the listed points in turn, turning through the mouse.
                const Vec3 p = g.actors_.player()->position;
                Vec3 to = o.route[route_at] - p;
                to.z = 0;
                if (length(to) < 70) { std::fprintf(stderr, "fight-route %zu reached at tick %u\n", route_at, g.game_tick_); ++route_at; }
                else {
                    const Vec3 point{o.route[route_at].x, o.route[route_at].y, eye.z};
                    aim.update(g, input, point, 8.f, dt);
                    float ye, pe, yaw, pitch;
                    Aim::angles(g, point, ye, pe, yaw, pitch);
                    input.mouse_y = 0;
                    if (aim.step == 2 && std::fabs(ye) < 25) input.forward_down = true;
                }
                if (frame % 240 == 0) std::fprintf(stderr, "fight-at %.0f,%.0f,%.0f tick %u\n", p.x, p.y, p.z, g.game_tick_);
            } else if (fighting && !dying && o.walk && aim.step != 1) {
                // Nobody in sight: walk on the way the player faces (--walk), turning along the walls.
                input.forward_down = true;
                const auto& f0 = g.camera_.frame0;
                const Vec3 eye_at = at(f0), forward = normalized(Vec3{-f0[8], -f0[9], 0});
                const Vec3 left{-forward.y, forward.x, 0};
                const float ahead = g.collision_->trace(eye_at, eye_at + forward * 120.f, Bounds{}, 0x200).fraction;
                if (ahead < 1) {
                    const float l = g.collision_->trace(eye_at, eye_at + left * 300.f, Bounds{}, 0x200).fraction;
                    const float r = g.collision_->trace(eye_at, eye_at - left * 300.f, Bounds{}, 0x200).fraction;
                    input.mouse_x = (l > r ? -1.f : 1.f) * 8.f;
                }
            }
            for (const auto& e : g.entities_)
                if (const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr) {
                    auto [it, fresh] = last.try_emplace(e.handle, a->position);
                    (void)fresh;
                    if (a->combat_state != 4 && a->combat_state != 5) {
                        const bool known = std::any_of(dead.begin(), dead.end(), [&](const Dead& d) { return d.bot == e.handle; });
                        if (!known) it->second = a->position;
                    }
                }
            if (wants) {
                if (pistol) { if (g.game_tick_ - toggle >= 40) { held = !held; toggle = g.game_tick_; } }
                else held = true;
            } else held = false;
            input.fire = held;
            const int magazine = g.actors_.player()->weapons[std::size_t(weapon)].magazine;
            std::map<std::uint32_t, std::pair<Vec3, int>> before;
            for (const auto& e : g.entities_)
                if (const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr)
                    before[e.handle] = {a->position, a->combat_state};
            advance(g, input, dt);
            const int now_magazine = g.actors_.player()->weapons[std::size_t(weapon)].magazine;
            if (dying && now_magazine < magazine) ++dying->after;
            if (now_magazine < 2) g.actors_.player()->weapons[std::size_t(weapon)].magazine = 6;
            for (const auto& [bot, was] : before) {
                const auto* a = g.actors_.find(bot);
                if (!a || was.second == 4 || was.second == 5 || (a->combat_state != 4 && a->combat_state != 5)) continue;
                Dead d{bot, g.game_tick_, {}, a->position, (a->position - was.first) * (1.f / std::max(dt, 1e-4f)),
                       slope_below(g, a->position), length(a->position - g.actors_.player()->position),
                       std::string(a->moving ? "moving" : a->attacking ? "attacking" : "standing") + (a->crouched ? "+crouched" : "") +
                           (!a->grounded ? "+airborne" : ""), a->animation, 0, {}, {}};
                bone(g, bot, "Bip01 Pelvis", d.pelvis);
                // --hitch MS: the frame after a death stalls this long (a shader compile, a blood decal on the first death).
                if (o.hitch > 0 && hitch_count++ % 2 == 0) hitch_next = o.hitch * .001f;
                std::fprintf(stderr, "fight-kill %u tick %u at %.0f,%.0f,%.0f distance %.0f clip %s state %s\n", bot, g.game_tick_,
                             a->position.x, a->position.y, a->position.z, d.distance, a->animation.c_str(), d.state.c_str());
                dead.push_back(std::move(d));
            }
            for (auto& d : dead) {
                Vec3 p{};
                if (!bone(g, d.bot, "Bip01 Pelvis", p)) continue;
                d.trail.push_back(p); d.ticks.push_back(g.game_tick_);
            }
        }
        substitution(g, o);
        if (o.reload && !o.substitute.empty()) {
            // A save made now, loaded again: the same body where it fell, still from the first frame.
            const auto path = std::filesystem::temp_directory_path() / ("ragdoll-reload-" + std::to_string(::getpid()) + ".psv");
            const Game::Entity* body = nullptr;
            for (const auto& e : g.entities_) if (e.alive && e.kind == 1 && e.name == o.substitute) body = &e;
            Vec3 before{}, first{}, later{};
            if (body) bone(g, body->handle, "Bip01 Pelvis", before);
            g.save(path);
            g.load(path);
            g.update(0, {});
            std::filesystem::remove(path);
            for (const auto& e : g.entities_) if (e.alive && e.kind == 1 && e.name == o.substitute) body = &e;
            if (body) bone(g, body->handle, "Bip01 Pelvis", first);
            for (int i = 0; i != 60; ++i) advance(g, {}, 1.f / 60);
            if (body) bone(g, body->handle, "Bip01 Pelvis", later);
            std::fprintf(stderr, "reload: pelvis before the save %.0f,%.0f,%.0f, after loading %.0f,%.0f,%.0f, 1 s later moved %.1f\n", before.x,
                         before.y, before.z, first.x, first.y, first.z, length(later - first));
            if (length(later - first) > 2) { std::fprintf(stderr, "SUBSTITUTE FAILED: the loaded body moves\n"); o.failed = true; }
            substitution(g, o);
        }
        for (const auto& d : dead) {
            float rise = 0, climb = 0, path = 0;
            for (std::size_t i = 1; i < d.trail.size(); ++i) {
                rise = std::max(rise, d.trail[i].z - d.pelvis.z);
                const float step = float(d.ticks[i] - d.ticks[i - 1]) * .001f;
                if (step > 0) climb = std::max(climb, (d.trail[i].z - d.trail[i - 1].z) / step);
                path += length(d.trail[i] - d.trail[i - 1]);
            }
            const Vec3 rest = d.trail.empty() ? d.pelvis : d.trail.back();
            const Vec3 moved = rest - d.pelvis;
            const auto& e = g.entities_[d.bot - 1];
            std::fprintf(stderr, "death %s bot %u %s rate %s weapon %d aim %s from fight dir %d when fight at %.0f,%.0f,%.0f slope %.0f steep150 0 "
                         "speed %.0f state %s clip %s rounds 0+%d powered %d rise %.1f climb %.0f path %.0f moved %.0f h %.0f v %.0f distance %.0f\n",
                         source.c_str(), d.bot, e.name.c_str(), o.rate.c_str(), int(weapon), o.aim.c_str(), o.dir, d.hull.x, d.hull.y, d.hull.z,
                         d.slope, std::hypot(d.velocity.x, d.velocity.y), d.state.c_str(), d.clip.c_str(), d.after,
                         int(e.ragdoll.state == State::active), rise, climb, path, length(moved), std::hypot(moved.x, moved.y), moved.z, d.distance);
        }
        if (std::getenv("RAGDOLL_DUMP")) dump();
        std::fprintf(stderr, "fight-end %zu deaths, %u ms, target %u\n", dead.size(), g.game_tick_ - begin, target);
    }

    static void kill(Game& g, std::uint32_t bot, Options& o, const std::string& source) {
        Pace pace{o.rate, 12345u + bot * 7919u + std::uint32_t(o.dir) * 104729u};
        if (const auto s = o.spots.find(bot); s != o.spots.end()) {
            if (s->second.first) g.actors_.set_position(bot, *s->second.first);
            o.push = s->second.second;
        }
        if (o.enable) {
            const std::string name = g.entities_[bot - 1].name;
            g.host_entity_visible(name, true);
            g.host_bot_enabled(name, !o.still);
        }
        if (o.still && !o.enable) g.host_bot_enabled(g.entities_[bot - 1].name, false);
        place(g);
        GameInput input{};
        auto* player = g.actors_.player();
        const float health = player->health;
        arm(g, o.weapon);
        // Let the scene run a moment, the player out of the way, as it would before a fight.
        for (std::uint32_t begin = g.game_tick_; g.game_tick_ - begin < std::uint32_t(o.delay);) {
            g.actors_.player()->health = health;
            advance(g, {}, pace.next());
        }
        auto* a = g.actors_.find(bot);
        if (!a || !a->alive || a->combat_state != 0) { std::fprintf(stderr, "death-skip %u not alive\n", bot); return; }
        Vec3 spot{};
        if (!vantage(g, a->position, o, spot)) { std::fprintf(stderr, "death-skip %u no vantage\n", bot); return; }
        const float offset = player->position.z - ground(g, player->position, 0, 400);
        g.actors_.set_position(g.player_, spot + Vec3{0, 0, std::isnan(offset) ? 40.f : offset});
        arm(g, o.weapon);
        Aim aim;
        const char* part = o.aim == "head" ? "Bip01 Head" : o.aim == "legs" ? "Bip01 L Calf" : "Bip01 Spine1";
        enum { engage, dying, done } phase = engage;
        std::uint32_t phase_tick = g.game_tick_, kill_tick = 0, last_magazine_tick = 0, rest_tick = 0;
        int before = 0, after = 0;
        int magazine = player->weapons[std::size_t(o.weapon)].magazine;
        Vec3 last = a->position, velocity{};
        Vec3 death_pelvis{}, death_at{}, hull_last{};
        float death_speed = 0, death_slope = NAN, death_steep = NAN;
        std::string state_at_death;
        bool fire_held = false;
        std::uint32_t fire_toggle = 0;
        std::vector<Vec3> trail; std::vector<std::uint32_t> ticks;
        const bool pistol = o.weapon == WeaponKind::cz75 || o.weapon == WeaponKind::magnum;
        std::fprintf(stderr, "death-begin %u\n", bot);
        for (int frame = 0; frame != 240 * 40; ++frame) {
            const float dt = pace.next();
            g.actors_.player()->health = health;
            input = {};
            a = g.actors_.find(bot);
            const Vec3 now = a->position;
            if (frame) velocity = (now - last) * (1.f / std::max(dt, 1e-4f));
            last = now;
            Vec3 target{};
            const bool alive = a->combat_state != 4 && a->combat_state != 5;
            bool wants = false;
            if (phase == engage) {
                if (!alive) {
                    phase = dying; kill_tick = g.game_tick_;
                } else {
                    bone(g, bot, part, target);
                    const float distance = length(target - at(g.camera_.frame0));
                    const float tolerance = std::max(.15f, std::atan(4.f / std::max(distance, 1.f)) * 57.3f);
                    const bool aimed = aim.update(g, input, target, tolerance, dt);
                    const float speed = std::hypot(velocity.x, velocity.y);
                    bool ready = true;
                    const std::uint32_t since = g.game_tick_ - phase_tick;
                    if (o.when == "running") ready = speed > 60 || since > 8000;
                    if (o.when == "steep") { const float s = slope_below(g, now); ready = (!std::isnan(s) && s > 20) || since > 15000; }
                    wants = aimed && ready;
                    if (since > 30000) { std::fprintf(stderr, "death-skip %u never killed at %.0f,%.0f,%.0f vantage %.0f,%.0f,%.0f rounds %d\n", bot, now.x, now.y, now.z, spot.x, spot.y, spot.z, before); break; }
                }
            }
            if (phase == dying) {
                if (after < o.after && g.game_tick_ - kill_tick < 3000 && bone(g, bot, "Bip01 Spine1", target)) {
                    wants = aim.update(g, input, target, .6f, dt);
                }
                trail.push_back({}); ticks.push_back(g.game_tick_);
                bone(g, bot, "Bip01 Pelvis", trail.back());
                hull_last = a->position;
                const bool resting = a->combat_state == 5 && (!g.ragdolls_ || g.ragdolls_->stats().awake == 0);
                if (!resting) rest_tick = 0;
                else if (!rest_tick) rest_tick = g.game_tick_;
                // RAGDOLL_FIXED_MS: run this long after the kill whatever the bodies do (same length with ragdolls off).
                if (const char* fixed = std::getenv("RAGDOLL_FIXED_MS")) { if (g.game_tick_ - kill_tick > std::uint32_t(std::atoi(fixed))) phase = done; }
                else if ((rest_tick && g.game_tick_ - rest_tick > 1000) || g.game_tick_ - kill_tick > 16000) phase = done;
            }
            if (phase == done) break;
            // Pistols need the trigger let go between rounds; hold it 40 ms, release 40 ms.
            if (wants) {
                if (pistol) {
                    if (g.game_tick_ - fire_toggle >= 40) { fire_held = !fire_held; fire_toggle = g.game_tick_; }
                } else fire_held = true;
            } else fire_held = false;
            input.fire = fire_held;
            const bool was_alive = alive;
            advance(g, input, dt);
            a = g.actors_.find(bot);
            const int m = g.actors_.player()->weapons[std::size_t(o.weapon)].magazine;
            if (m < magazine) {
                if (was_alive && (a->combat_state != 4 && a->combat_state != 5)) ++before;
                else if (phase == dying) ++after;
                else ++before; // The killing round.
                last_magazine_tick = g.game_tick_;
            }
            if (m < 2) { g.actors_.player()->weapons[std::size_t(o.weapon)].magazine = 6; magazine = 6; }
            else magazine = m;
            if (was_alive && (a->combat_state == 4 || a->combat_state == 5) && phase == engage) {
                // The moment of death: where, how fast, on what ground.
                death_at = a->position;
                death_speed = std::hypot(velocity.x, velocity.y);
                death_slope = slope_below(g, death_at);
                death_steep = steepest(g, death_at, 150);
                bone(g, bot, "Bip01 Pelvis", death_pelvis);
                state_at_death = a->moving ? "moving" : a->attacking ? "attacking" : "standing";
                if (!a->grounded) state_at_death += "+airborne";
                phase = dying; kill_tick = g.game_tick_;
                trail.push_back(death_pelvis); ticks.push_back(g.game_tick_);
                std::fprintf(stderr, "death-kill %u tick %u clip %s\n", bot, g.game_tick_, a->animation.c_str());
            }
        }
        (void)last_magazine_tick;
        if (!kill_tick) {
            std::fprintf(stderr, "death-end %u\n", bot);
            if (!o.expect.empty()) { std::fprintf(stderr, "EXPECT FAILED: no kill\n"); o.failed = true; }
            return;
        }
        // Drawn pelvis: highest rise, fastest climb, travel.
        float rise = 0, climb = 0, path = 0;
        for (std::size_t i = 1; i < trail.size(); ++i) {
            rise = std::max(rise, trail[i].z - trail[0].z);
            const float dt = float(ticks[i] - ticks[i - 1]) * .001f;
            if (dt > 0) climb = std::max(climb, (trail[i].z - trail[i - 1].z) / dt);
            path += length(trail[i] - trail[i - 1]);
        }
        const Vec3 rest = trail.empty() ? death_pelvis : trail.back();
        const Vec3 moved = rest - death_pelvis;
        const float rest_floor = ground(g, rest, 4, 600);
        const auto& e = g.entities_[bot - 1];
        std::fprintf(stderr, "death %s bot %u %s rate %s weapon %d aim %s from %s dir %d when %s at %.0f,%.0f,%.0f slope %.0f steep150 %.0f "
                     "speed %.0f state %s clip %s rounds %d+%d powered %d rise %.1f climb %.0f path %.0f moved %.0f h %.0f v %.0f rest_above %.0f vantage %.0f,%.0f,%.0f hull_moved %.0f\n",
                     source.c_str(), bot, e.name.c_str(), o.rate.c_str(), int(o.weapon), o.aim.c_str(), o.from.c_str(), o.dir, o.when.c_str(),
                     death_at.x, death_at.y, death_at.z, death_slope, death_steep, death_speed, state_at_death.c_str(), a->animation.c_str(),
                     before, after, g.ragdolls_ ? int(e.ragdoll.state == State::active) : -1, rise, climb, path, length(moved),
                     std::hypot(moved.x, moved.y), moved.z, rest.z - rest_floor, spot.x, spot.y, spot.z, length(hull_last - death_at));
        substitution(g, o);
        if (!o.expect.empty()) {
            const float side = std::hypot(moved.x, moved.y), drop = -moved.z;
            const float settled = rest_tick ? float(rest_tick - kill_tick) : INFINITY;
            Vec3 head{};
            bone(g, bot, "Bip01 Head", head);
            const bool buried = inside_solid(g, rest, death_at) || inside_solid(g, head, death_at);
            std::fprintf(stderr, "expect %s: dropped %.0f, sideways %.0f, travelled %.0f, rose %.1f, at rest %.0f ms after the kill, inside a brush %d\n",
                         o.expect.c_str(), drop, side, length(moved), rise, settled, int(buried));
            const bool fell = o.expect == "fall" && drop >= o.expect_min && drop <= o.expect_max && side <= o.expect_reach;
            const bool stayed = o.expect == "stay" && length(moved) <= o.expect_min;
            if (!(fell || stayed) || rise > o.max_rise || settled > o.rest_ms || buried) {
                std::fprintf(stderr, "EXPECT FAILED: bot %u\n", bot);
                o.failed = true;
            }
        }
        std::fprintf(stderr, "death-end %u\n", bot);
    }
};
}

int main(int argc, char** argv) {
    if (argc < 4) { std::cerr << "usage: check_ragdoll_play ROOT SOURCE (--sites | --kill [options] [handle ...])\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-ragdoll-play-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    pusu::Settings settings;
    settings.ragdolls = std::getenv("RAGDOLL_OFF") == nullptr;
    pusu::Interface ui(assets, settings, materials);
    pusu::Media media(assets, settings);
    ui.set_media(media);
    pusu::Game game(assets, materials, settings, ui, media);
    game.resize(3840, 2160);
    using Probe = pusu::RagdollPlayProbe;
    game.boot();
    const std::string source = argv[2];
    if (source.ends_with(".psv")) {
        game.load(source);
        game.update(0, {});
    } else {
        game.start_chapter(source);
        game.update(0, {});
        for (int i = 0; i < 180 * 60 && !game.controlled_player(); ++i) Probe::advance(game, {}, 1.f / 60);
    }
    if (!game.controlled_player()) { std::cerr << "player never controllable\n"; return 1; }
    for (int i = 0; i != 30; ++i) Probe::advance(game, {}, 1.f / 60);
    const std::string label = std::filesystem::path(source).stem().string();
    std::fprintf(stderr, "level %s\n", std::string(game.level_name()).c_str());
    if (std::string_view(argv[3]) == "--sites") { Probe::sites(game, label); return 0; }
    if (std::string_view(argv[3]) == "--edges") { Probe::edges(game, label); return 0; }
    if (std::string_view(argv[3]) == "--stairs" && argc >= 6) {
        // --stairs x,y,z R: brushes and drawn world surfaces inside a box of half size R around
        // the point (shader, contents, trace mask, vertical extent), then along +x/-x/+y/-y the
        // height of the highest drawn triangle every 4 units (the steps as the eye sees them).
        pusu::Vec3 c{}; std::sscanf(argv[4], "%f,%f,%f", &c.x, &c.y, &c.z);
        const float r = std::stof(argv[5]);
        const auto& L = *game.level_;
        std::map<std::string, int> brushes;
        for (std::uint32_t b = 0; b != L.brushes.size(); ++b) {
            // Brush bounds from its axial sides (the first six in this format are the box).
            float lo[3] = {-1e9f, -1e9f, -1e9f}, hi[3] = {1e9f, 1e9f, 1e9f};
            for (std::uint32_t s = 0; s != L.brushes[b].side_count; ++s) {
                const auto& p = L.planes[L.brush_sides[L.brushes[b].first_side + s].plane];
                for (int a = 0; a != 3; ++a) {
                    const float n = a == 0 ? p.normal.x : a == 1 ? p.normal.y : p.normal.z;
                    if (n > .999f) hi[a] = std::min(hi[a], p.distance);
                    if (n < -.999f) lo[a] = std::max(lo[a], -p.distance);
                }
            }
            const float cc[3] = {c.x, c.y, c.z};
            bool inside = true;
            for (int a = 0; a != 3; ++a) inside = inside && lo[a] < cc[a] + r && hi[a] > cc[a] - r;
            if (!inside) continue;
            const auto& sh = L.shaders[L.brushes[b].shader];
            char key[256];
            std::snprintf(key, sizeof key, "%s contents %x mask %x", sh.name.c_str(), sh.contents, game.collision_->brush_trace_mask(b));
            ++brushes[key];
        }
        for (const auto& [k, n] : brushes) std::printf("brushes %d %s\n", n, k.c_str());
        std::map<std::string, int> surfaces;
        struct Tri { pusu::Vec3 a, b, c; };
        std::vector<Tri> tris;
        for (const auto& s : L.surfaces) {
            bool near = false;
            for (std::uint32_t v = 0; v != s.vertex_count && !near; ++v) {
                const auto p = L.vertices[s.first_vertex + v].position;
                near = std::fabs(p.x - c.x) < r && std::fabs(p.y - c.y) < r && std::fabs(p.z - c.z) < r;
            }
            if (!near) continue;
            const auto& sh = L.shaders[s.shader];
            char key[256];
            std::snprintf(key, sizeof key, "%s type %u contents %x flags %x", sh.name.c_str(), unsigned(s.type), sh.contents, sh.surface_flags);
            ++surfaces[key];
            if (s.type == pusu::SurfaceType::patch) continue;
            for (std::uint32_t i = 0; i + 2 < s.index_count; i += 3) {
                const auto at = [&](std::uint32_t k) { return L.vertices[s.first_vertex + L.indices[s.first_index + i + k]].position; };
                tris.push_back({at(0), at(1), at(2)});
            }
        }
        for (const auto& [k, n] : surfaces) std::printf("surfaces %d %s\n", n, k.c_str());
        const auto top = [&](float x, float y) {
            float best = NAN;
            for (const auto& t : tris) {
                const float d = (t.b.y - t.c.y) * (t.a.x - t.c.x) + (t.c.x - t.b.x) * (t.a.y - t.c.y);
                if (std::fabs(d) < 1e-6f) continue;
                const float u = ((t.b.y - t.c.y) * (x - t.c.x) + (t.c.x - t.b.x) * (y - t.c.y)) / d;
                const float v = ((t.c.y - t.a.y) * (x - t.c.x) + (t.a.x - t.c.x) * (y - t.c.y)) / d;
                if (u < 0 || v < 0 || u + v > 1) continue;
                const float z = u * t.a.z + v * t.b.z + (1 - u - v) * t.c.z;
                if (z < c.z + r && (std::isnan(best) || z > best)) best = z;
            }
            return best;
        };
        for (const auto [dx, dy] : {std::pair{1.f, 0.f}, {-1.f, 0.f}, {0.f, 1.f}, {0.f, -1.f}}) {
            std::printf("drawn %+.0f,%+.0f:", dx, dy);
            for (float s = 0; s <= r; s += 4) std::printf(" %.0f", top(c.x + dx * s, c.y + dy * s));
            std::printf("\n");
        }
        return 0;
    }
    if (std::string_view(argv[3]) == "--profile" && argc >= 7) {
        // --profile x,y,z dx,dy LENGTH: ground every 8 units along the line, as the mover and the
        // ragdolls see it (mask 0x200) and as rounds see it (mask 0x400: what is drawn solid).
        pusu::Vec3 p{}; float dx = 0, dy = 0;
        std::sscanf(argv[4], "%f,%f,%f", &p.x, &p.y, &p.z); std::sscanf(argv[5], "%f,%f", &dx, &dy);
        for (float s = 0; s <= std::stof(argv[6]); s += 8) {
            const pusu::Vec3 q{p.x + dx * s, p.y + dy * s, p.z};
            const auto down = [&](std::uint32_t mask) { const auto t = game.collision_->trace({q.x, q.y, q.z + 200}, {q.x, q.y, q.z - 600}, pusu::Bounds{}, mask); return t.hit ? t.end.z : NAN; };
            std::printf("profile %.0f %.0f,%.0f collision %.1f impact %.1f\n", s, q.x, q.y, down(0x200), down(0x400));
        }
        return 0;
    }
    const bool fighting = std::string_view(argv[3]) == "--fight";
    if (!fighting && std::string_view(argv[3]) != "--kill") { std::cerr << "unknown mode\n"; return 2; }
    float fight_seconds = 40, approach = 250;
    Probe::Options o;
    for (int i = 4; i < argc; ++i) {
        const std::string_view a = argv[i];
        const auto value = [&] { if (i + 1 >= argc) throw std::runtime_error("missing value"); return std::string(argv[++i]); };
        if (a == "--rate") o.rate = value();
        else if (a == "--aim") o.aim = value();
        else if (a == "--from") o.from = value();
        else if (a == "--when") o.when = value();
        else if (a == "--after") o.after = std::stoi(value());
        else if (a == "--dir") o.dir = std::stoi(value());
        else if (a == "--delay") o.delay = std::stoi(value());
        else if (a == "--seconds") fight_seconds = std::stof(value());
        else if (a == "--walk") o.walk = true;
        else if (a == "--substitute") o.substitute = value();
        else if (a == "--reload") o.reload = true;
        else if (a == "--enable") o.enable = true;
        else if (a == "--still") o.still = true;
        else if (a == "--spots") {
            std::ifstream in(value());
            std::string line;
            while (std::getline(in, line)) {
                std::istringstream row(line);
                std::uint32_t handle; std::string x, y, z; float px, py;
                if (!(row >> handle >> x >> y >> z >> px >> py)) continue;
                std::optional<pusu::Vec3> at;
                if (x != "-") at = pusu::Vec3{std::stof(x), std::stof(y), std::stof(z)};
                o.spots[handle] = {at, pusu::Vec3{px, py, 0}};
                o.bots.push_back(handle);
            }
        }
        else if (a == "--push") { pusu::Vec3 v{}; if (std::sscanf(value().c_str(), "%f,%f", &v.x, &v.y) != 2) throw std::runtime_error("--push x,y"); o.push = v; }
        else if (a == "--hitch") o.hitch = std::stof(value());
        else if (a == "--cease") o.cease = std::stof(value());
        else if (a == "--route") {
            std::stringstream list(value());
            std::string item;
            while (std::getline(list, item, ';')) { pusu::Vec3 v{}; std::sscanf(item.c_str(), "%f,%f", &v.x, &v.y); o.route.push_back(v); }
        }
        else if (a == "--at") { pusu::Vec3 v{}; if (std::sscanf(value().c_str(), "%f,%f,%f", &v.x, &v.y, &v.z) != 3) throw std::runtime_error("--at x,y,z"); o.start = v; }
        else if (a == "--approach") approach = std::stof(value());
        else if (a == "--expect") {
            const auto v = value();
            char kind[16]{};
            const int n = std::sscanf(v.c_str(), "%15[a-z],%f,%f,%f", kind, &o.expect_min, &o.expect_max, &o.expect_reach);
            o.expect = kind;
            if (!((o.expect == "fall" && n == 4) || (o.expect == "stay" && n == 2))) throw std::runtime_error("--expect fall,MIN,MAX,REACH | stay,TRAVEL");
        }
        else if (a == "--weapon") {
            const auto w = value();
            o.keep_weapon = w == "own";
            o.weapon = w == "cz75" ? pusu::WeaponKind::cz75 : w == "uzi" ? pusu::WeaponKind::uzi : w == "ak101" ? pusu::WeaponKind::ak101 :
                       w == "m4" ? pusu::WeaponKind::m4 : w == "baba" ? pusu::WeaponKind::baba : pusu::WeaponKind::magnum;
        } else o.bots.push_back(std::uint32_t(std::stoul(std::string(a))));
    }
    if (fighting) {
        Probe::fight(game, o, label, fight_seconds, approach);
        if (const char* out = std::getenv("RAGDOLL_STATE_OUT")) Probe::write_state(game, out);
        return o.failed ? 1 : 0;
    }
    if (o.bots.empty())
        for (const auto& e : game.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != game.player_ ? game.actors_.find(e.handle) : nullptr;
            if (a && a->alive && a->combat_state == 0) o.bots.push_back(e.handle);
        }
    const auto snapshot = temporary / "start.psv";
    game.save(snapshot);
    for (const auto bot : o.bots) {
        game.load(snapshot);
        game.update(0, {});
        Probe::kill(game, bot, o, label);
    }
    // RAGDOLL_STATE_OUT=path: the game state at the end (compare ragdolls on and off byte for byte).
    if (const char* out = std::getenv("RAGDOLL_STATE_OUT")) Probe::write_state(game, out);
    return o.failed ? 1 : 0;
}
