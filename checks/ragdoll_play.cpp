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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace pusu {
struct RagdollPlayProbe {
    using State = Game::Entity::Ragdoll::State;

    struct Options {
        std::string rate = "60", aim = "chest", from = "any", when = "now";
        WeaponKind weapon = WeaponKind::magnum;
        int after = 2, dir = 0, delay = 1500;
        // --limit TRAVEL,DROP: fail when the drawn pelvis ends further than TRAVEL from where
        // the enemy died, or more than DROP below it (it went over an edge), or no kill happened.
        float max_travel = -1, max_drop = -1;
        bool failed = false;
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
            std::printf("player %s weapons %d %d selected %d ammunition %d %d %d %d %d\n", source.c_str(), int(p->weapon_slots[0]),
                        int(p->weapon_slots[1]), int(p->selected_slot), p->ammunition[0], p->ammunition[1], p->ammunition[2],
                        p->ammunition[3], p->ammunition[4]);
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

    // A place to shoot from: open, standing room, line of sight to the enemy's chest.
    static bool vantage(Game& g, Vec3 enemy, const Options& o, Vec3& out) {
        const float floor = ground(g, enemy, 10, 300);
        if (std::isnan(floor)) return false;
        const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
        struct Candidate { Vec3 p; float rise; };
        std::vector<Candidate> found;
        for (int i = 0; i != 16; ++i) {
            const float a = float(i) * 0.3926991f;
            for (float d : {380.f, 520.f, 680.f, 260.f}) {
                const Vec3 q{enemy.x + std::cos(a) * d, enemy.y + std::sin(a) * d, floor + 260};
                const float h = ground(g, q, 0, 600);
                if (std::isnan(h) || std::fabs(h - floor) > 400) continue;
                if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, hull, 0x200).hit) continue;
                if (!clear(g, {q.x, q.y, h + 60}, {enemy.x, enemy.y, floor + 60})) continue;
                found.push_back({{q.x, q.y, h}, h - floor});
                break;
            }
        }
        if (o.from == "below") std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.rise < b.rise; });
        if (o.from == "above") std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.rise > b.rise; });
        if (found.empty()) return false;
        out = found[std::size_t(o.dir) % found.size()].p;
        return true;
    }

    static void kill(Game& g, std::uint32_t bot, Options& o, const std::string& source) {
        Pace pace{o.rate, 12345u + bot * 7919u + std::uint32_t(o.dir) * 104729u};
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
                    if (since > 30000) { std::fprintf(stderr, "death-skip %u never killed\n", bot); break; }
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
                if ((rest_tick && g.game_tick_ - rest_tick > 1000) || g.game_tick_ - kill_tick > 16000) phase = done;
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
        if (!kill_tick) { std::fprintf(stderr, "death-end %u\n", bot); o.failed = o.max_travel >= 0; return; }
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
        if (o.max_travel >= 0 && (length(moved) > o.max_travel || -moved.z > o.max_drop)) {
            std::fprintf(stderr, "LIMIT EXCEEDED: bot %u moved %.0f (limit %.0f), dropped %.0f (limit %.0f)\n", bot,
                         length(moved), o.max_travel, -moved.z, o.max_drop);
            o.failed = true;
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
    if (std::string_view(argv[3]) != "--kill") { std::cerr << "unknown mode\n"; return 2; }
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
        else if (a == "--limit") {
            const auto v = value();
            if (std::sscanf(v.c_str(), "%f,%f", &o.max_travel, &o.max_drop) != 2) throw std::runtime_error("--limit TRAVEL,DROP");
        }
        else if (a == "--weapon") {
            const auto w = value();
            o.weapon = w == "cz75" ? pusu::WeaponKind::cz75 : w == "uzi" ? pusu::WeaponKind::uzi : w == "ak101" ? pusu::WeaponKind::ak101 :
                       w == "m4" ? pusu::WeaponKind::m4 : w == "baba" ? pusu::WeaponKind::baba : pusu::WeaponKind::magnum;
        } else o.bots.push_back(std::uint32_t(std::stoul(std::string(a))));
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
    return o.failed ? 1 : 0;
}
