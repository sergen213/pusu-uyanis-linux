// Headless ragdoll probe on imported data: stages enemy deaths on steep ground and
// measures how the drawn pelvis moves around the hand-off from the dying clip.
//
//   check_ragdoll_steep ROOT CHAPTER --scan
//       lists slopes, ledges and stairs near the player and the enemies
//   check_ragdoll_steep ROOT CHAPTER x,y,z[,yaw[,region[,seed]]] ...
//       kills the nearest enemy at each site (one site per run, from the same snapshot)
//       and prints the pelvis every 50 ms from 0.3 s before the hand-off to 1 s after,
//       then peak speed, rise and travel in the first 0.5 s after the hand-off.
//
// Runs on a fixed 1/60 s clock with dummy video and audio; no GPU, no window.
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
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace pusu {
struct RagdollViewProbe {
    using State = Game::Entity::Ragdoll::State;
    static float ground(Game& g, Vec3 p, float up, float down, Vec3* normal = nullptr) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        if (!t.hit || t.fraction <= 0) return NAN;
        if (normal) *normal = t.normal;
        return t.end.z;
    }
    static void advance(Game& g) {
        g.media_.update(1.f / 60);
        g.update(1.f / 60, {});
    }
    static int pelvis_bone(const Mesh& mesh) {
        for (std::size_t i = 0; i != mesh.bones.size(); ++i)
            if (mesh.bones[i].name == "Bip01 Pelvis") return int(i);
        return -1;
    }
    // Drawn pelvis: the ragdoll's, or the animated body.
    static bool pelvis(Game& g, std::uint32_t bot, Vec3& out) {
        const auto& e = g.entities_[bot - 1];
        for (std::size_t p = 0; p != e.model.parts.size(); ++p) {
            const auto& part = e.model.parts[p];
            if (!part.mesh || part.pose.size() != part.mesh->bones.size() || part.pose.empty()) continue;
            const int bone = pelvis_bone(*part.mesh);
            if (bone < 0) continue;
            if (e.ragdoll.state == State::active && e.ragdoll.part == p)
                out = transform_point(multiply(e.ragdoll.world, e.ragdoll.pose[std::size_t(bone)]), {});
            else out = transform_point(multiply(g.actors_.frame(bot, 1), part.pose[std::size_t(bone)]), {});
            return true;
        }
        return false;
    }

    // The pelvis of the animated (original) body.
    static bool animated_pelvis(Game& g, std::uint32_t bot, Vec3& out) {
        const auto& e = g.entities_[bot - 1];
        for (const auto& part : e.model.parts) {
            if (!part.mesh || part.pose.size() != part.mesh->bones.size() || part.pose.empty()) continue;
            const int bone = pelvis_bone(*part.mesh);
            if (bone < 0) continue;
            out = transform_point(multiply(g.actors_.frame(bot, 1), part.pose[std::size_t(bone)]), {});
            return true;
        }
        return false;
    }
    // Drawn world position of a named bone.
    static bool drawn_bone(Game& g, std::uint32_t bot, const char* name, Vec3& out) {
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
    static constexpr const char* bones[] = {"Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Head", "Bip01 L UpperArm",
        "Bip01 L Forearm", "Bip01 L Hand", "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 R Hand", "Bip01 L Thigh",
        "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot"};
    // A round from 300 units away along +X (turned by `yaw`), at a named bone.
    static bool fire(Game& g, std::uint32_t bot, const char* bone, float yaw, bool killing) {
        Vec3 target{};
        if (!drawn_bone(g, bot, bone, target)) throw std::runtime_error("no such bone");
        // A point a little along the bone, inside its body part.
        const Vec3 direction{std::cos(yaw), std::sin(yaw), 0};
        const Vec3 origin = target - direction * 300.f;
        if (killing) {
            g.ragdoll_shots_.push_back({origin, direction, 290.f, 57.f, bot});
            return true;
        }
        return g.ragdolls_->shot(origin, direction, 400, 57);
    }
    static void scan(Game& g) {
        std::vector<Vec3> centres{g.actors_.player()->position};
        for (const auto& e : g.entities_) {
            if (!e.alive || e.kind != 1 || e.handle == g.player_) continue;
            if (const auto* a = g.actors_.find(e.handle); a && a->alive) {
                std::cout << "bot " << e.handle << ' ' << e.name << " at " << a->position.x << ',' << a->position.y << ','
                          << a->position.z << '\n';
                if (centres.size() < 10) centres.push_back(a->position);
            }
        }
        struct Spot { Vec3 p; float slope, drop; };
        std::vector<Spot> spots;
        for (const auto& c : centres) {
            for (int gy = -40; gy <= 40; ++gy) for (int gx = -40; gx <= 40; ++gx) {
                const Vec3 q{c.x + gx * 24.f, c.y + gy * 24.f, c.z + 60};
                Vec3 n{};
                const float h = ground(g, q, 0, 400, &n);
                if (std::isnan(h) || n.z <= 0 || std::fabs(h - (c.z - 40)) > 160) continue;
                // A standing hull must fit here.
                const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
                if (g.collision_->trace({q.x, q.y, h + 50}, {q.x, q.y, h + 50.5f}, hull, 0x200).hit) continue;
                float drop = 0;
                for (int k = 0; k != 8; ++k) {
                    const float a = float(k) * .785398f;
                    const Vec3 s{q.x + std::cos(a) * 48, q.y + std::sin(a) * 48, h + 40};
                    if (g.collision_->trace({q.x, q.y, h + 40}, s, Bounds{}, 0x200).hit) continue;
                    const float below = ground(g, s, 0, 400);
                    if (!std::isnan(below) && h - below < 260) drop = std::max(drop, h - below);
                }
                const float slope = std::acos(std::clamp(n.z, -1.f, 1.f)) * 57.2958f;
                if (slope >= 25 || drop >= 40) spots.push_back({{q.x, q.y, h}, slope, drop});
            }
        }
        std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b) {
            return std::max(a.slope, a.drop * .5f) > std::max(b.slope, b.drop * .5f);
        });
        std::vector<Vec3> taken;
        for (const auto& s : spots) {
            bool near = false;
            for (const auto& t : taken) near |= length(t - s.p) < 120;
            if (near || taken.size() >= 40) continue;
            taken.push_back(s.p);
            std::cout << "spot " << s.p.x << ',' << s.p.y << ',' << s.p.z << " slope " << s.slope << " drop48 " << s.drop << '\n';
        }
    }

    struct Site { Vec3 at; float yaw{}; int region{-1}; std::uint32_t seed{}; bool has_yaw{}, has_seed{}; std::uint32_t bot{}; };

    static void kill(Game& g, const Site& site) {
        float best = 1e30f;
        std::uint32_t bot = site.bot;
        for (const auto& e : g.entities_) {
            if (!e.alive || e.kind != 1 || e.handle == g.player_) continue;
            auto* a = g.actors_.find(e.handle);
            if (!a) continue;
            a->ai.enabled = false;
            if (!site.bot && a->alive && a->combat_state == 0 && length(a->position - site.at) < best) { best = length(a->position - site.at); bot = e.handle; }
        }
        if (!bot) throw std::runtime_error("No living enemy to stage");
        auto* a = g.actors_.find(bot);
        if (!site.bot) {
            Vec3 at = site.at;
            const float floor = ground(g, at, 60, 300);
            if (std::isnan(floor)) throw std::runtime_error("No ground at site");
            at.z = floor;
            const float offset = a->position.z - ground(g, a->position, 0, 400);
            g.actors_.set_position(bot, at + Vec3{0, 0, offset});
        }
        if (site.has_yaw) g.host_rotate(bot, 0, site.yaw, true);
        const float health = g.actors_.player()->health;
        (void)best;
        for (int i = 0; i != 24; ++i) { g.actors_.player()->health = health; advance(g); }
        a = g.actors_.find(bot);
        if (site.region >= 0) a->hit_region = site.region;
        if (site.has_seed) g.actors_.random_state_ = site.seed;
        Vec3 standing{};
        pelvis(g, bot, standing);
        // RAGDOLL_KILLSHOT=bone: the killing round hits that bone (the game finds its hit box 10 units short).
        if (const char* bone = std::getenv("RAGDOLL_KILLSHOT")) fire(g, bot, bone, .5f, true);
        g.actors_.hurt(bot, 100000, g.player_);
        // RAGDOLL_PASSIVE: as when eight bodies are already dying, the body starts at the clip's end.
        if (std::getenv("RAGDOLL_PASSIVE")) g.entities_[bot - 1].ragdoll.state = State::waiting;
        const Vec3 at = a->position;
        Vec3 normal{};
        const float under = ground(g, at, 0, 400, &normal);
        std::printf("site %.0f,%.0f,%.0f yaw %.0f bot %u %s clip %s region %d seed %u ground %.0f below, slope %.0f, centre %s\n",
                    at.x, at.y, at.z, site.yaw, bot, g.entities_[bot - 1].name.c_str(), a->animation.c_str(), site.region, site.seed,
                    at.z - under, std::acos(std::clamp(normal.z, -1.f, 1.f)) * 57.2958f,
                    (g.collision_->point_contents(at) & 1) ? "INSIDE SOLID" : "free");
        if (std::getenv("RAGDOLL_BRUSHES")) {
            // Solid brushes around the standing hull, as the ragdoll world sees them.
            const auto& level = *g.level_;
            const auto inside = [&](std::size_t b, Vec3 p) {
                const auto& brush = level.brushes[b];
                for (std::uint32_t k = 0; k != brush.side_count; ++k) {
                    const auto& plane = level.planes[level.brush_sides[brush.first_side + k].plane];
                    if (dot(plane.normal, p) - plane.distance > 0) return false;
                }
                return true;
            };
            const auto t = g.collision_->trace(at, at - Vec3{0, 0, 400}, Bounds{}, 0x200);
            std::printf("  ground trace from the hull centre: brush %d at %.1f\n", t.brush, t.end.z);
            const auto& hull = a->hull;
            for (const auto b : level.leaf_brushes) {
                if (!(g.collision_->brush_trace_mask(b) & 0x200u)) continue;
                const bool c = inside(b, at), top = inside(b, at + Vec3{0, 0, hull.maximum.z - 1}),
                           bottom = inside(b, at + Vec3{0, 0, hull.minimum.z + 1}), below = inside(b, at + Vec3{0, 0, hull.minimum.z - 4});
                if (c || top || bottom || below)
                    std::printf("  brush %u: centre %d top %d feet %d under the feet %d\n", b, c, top, bottom, below);
            }
        }
        std::fflush(stdout);
        // Drawn pelvis every 1/60 s from the kill until the body rests 4 s after the clip's end.
        std::vector<Vec3> trail{standing};
        std::vector<float> follow; // Drawn pelvis to the clip's pelvis while dying.
        int handoff = -1, release = -1;
        for (int i = 0; i != 30 * 60; ++i) {
            g.actors_.player()->health = health;
            advance(g);
            Vec3 p{};
            if (!pelvis(g, bot, p)) throw std::runtime_error("No skinned part");
            trail.push_back(p);
            const int index = int(trail.size()) - 1;
            // RAGDOLL_SHOT=frame:bone fires one round at a bone while the body dies; RAGDOLL_BONES prints every part.
            if (const char* shot = std::getenv("RAGDOLL_SHOT")) {
                int at = 0; char bone[64]{};
                if (std::sscanf(shot, "%d:%63[^\n]", &at, bone) == 2 && index == at)
                    std::printf("  shot at frame %d %s: %s\n", index, bone,
                                fire(g, bot, bone, std::getenv("RAGDOLL_YAW") ? float(std::atof(std::getenv("RAGDOLL_YAW"))) : .5f, false) ? "hit" : "missed");
            }
            if (std::getenv("RAGDOLL_BONES")) {
                std::printf("  bones %d", index);
                for (const char* name : bones) { Vec3 b{}; drawn_bone(g, bot, name, b); std::printf(" %.2f,%.2f,%.2f", b.x, b.y, b.z); }
                std::printf("\n");
            }
            if (Vec3 clip{}; release < 0 && g.actors_.find(bot)->combat_state == 4 && animated_pelvis(g, bot, clip))
            {
                follow.push_back(length(clip - p));
                if (std::getenv("RAGDOLL_FOLLOW") && index % 6 == 0)
                    std::printf("  follow %+5d ms drawn %.0f,%.0f,%.0f clip %.0f,%.0f,%.0f off %.1f\n", (index - 1) * 1000 / 60,
                                p.x, p.y, p.z, clip.x, clip.y, clip.z, length(clip - p));
            }
            const auto state = g.entities_[bot - 1].ragdoll.state;
            if (handoff < 0 && state == State::active) handoff = index;
            if (release < 0 && g.actors_.find(bot)->combat_state == 5) release = index;
            if (state == State::declined) { std::printf("  ragdoll declined\n"); return; }
            if (release >= 0 && index - release > 4 * 60 && g.ragdolls_->stats().awake == 0) break;
        }
        if (handoff < 0 || release < 0) { std::printf("  no hand-off\n"); return; }
        const auto speed = [&](int i) { return i > 0 ? length(trail[std::size_t(i)] - trail[std::size_t(i - 1)]) * 60.f : 0.f; };
        for (int i = 0; i < std::min<int>(int(trail.size()), release + 60); i += (i < release - 12 ? 6 : 3)) {
            const Vec3 p = trail[std::size_t(i)];
            std::printf("  %+5d ms%s pelvis %8.1f %8.1f %8.1f  d %6.1f %6.1f %6.1f  speed %6.0f\n", (i - release) * 1000 / 60,
                        i == handoff ? " H" : i == release ? " R" : "  ", p.x, p.y, p.z, p.x - standing.x, p.y - standing.y,
                        p.z - standing.z, speed(i));
        }
        float peak_dying = 0, peak_after = 0, rise = -1e9f;
        for (int i = handoff + 1; i <= release; ++i) peak_dying = std::max(peak_dying, speed(i));
        for (int i = release + 1; i <= std::min<int>(int(trail.size()) - 1, release + 30); ++i) peak_after = std::max(peak_after, speed(i));
        for (int i = handoff; i != int(trail.size()); ++i) rise = std::max(rise, trail[std::size_t(i)].z - trail[std::size_t(handoff)].z);
        const Vec3 at_release = trail[std::size_t(release)];
        const float hang = at_release.z - ground(g, at_release, 10, 600);
        // Did the body pass through the level? The pelvis inside a solid brush, or a straight
        // line from the kill to the rest place that crosses one.
        const bool inside = (g.collision_->point_contents(trail.back()) & 1) != 0;
        const bool crossed = g.collision_->trace(standing, trail.back(), Bounds{}, 0x200).hit;
        const float rest_floor = ground(g, trail.back(), 4, 600);
        std::printf("  rest pelvis %.0f,%.0f,%.0f: %s, %s, %.0f above the ground below it\n", trail.back().x, trail.back().y,
                    trail.back().z, inside ? "INSIDE SOLID" : "in open space", crossed ? "PATH CROSSES A BRUSH" : "clear path",
                    trail.back().z - rest_floor);
        const Vec3 half = trail[std::size_t(std::min<int>(int(trail.size()) - 1, release + 30))] - at_release;
        const Vec3 rest = trail.back() - at_release;
        std::printf("  result: dying %.2f s; physical from %+.2f s; pelvis %.0f above ground at the clip end; peak speed dying %.0f, "
                    "after the end %.0f u/s; highest rise %.1f; 0.5 s after the end moved %.1f (h %.1f, v %.1f); rest moved %.1f "
                    "(h %.1f, v %.1f)\n", (release - 1) / 60.0, (handoff - 1) / 60.0, hang, peak_dying, peak_after, rise,
                    length(half), std::hypot(half.x, half.y), half.z, length(rest), std::hypot(rest.x, rest.y), rest.z);
        if (!follow.empty()) {
            std::sort(follow.begin(), follow.end());
            std::printf("  clip: drawn pelvis from the clip's pelvis while dying: median %.1f, at 90%% %.1f, at most %.1f\n",
                        follow[follow.size() / 2], follow[follow.size() * 9 / 10], follow.back());
        }
        if (g.ragdolls_) {
            const auto st = g.ragdolls_->stats();
            std::printf("  cost: worst step %.3f ms\n", st.worst_step_ms);
        }
    }
};
}

int main(int argc, char** argv) {
    if (argc < 4) { std::cerr << "usage: check_ragdoll_steep ROOT CHAPTER (--scan | x,y,z[,yaw[,region[,seed]]]...)\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-ragdoll-steep-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    pusu::Settings settings;
    settings.ragdolls = true;
    pusu::Interface ui(assets, settings, materials);
    pusu::Media media(assets, settings);
    ui.set_media(media);
    pusu::Game game(assets, materials, settings, ui, media);
    using Probe = pusu::RagdollViewProbe;
    game.boot();
    game.start_chapter(argv[2]);
    game.update(0, {});
    for (int i = 0; i < 180 * 60 && !game.controlled_player(); ++i) Probe::advance(game);
    if (!game.controlled_player()) { std::cerr << "player never controllable\n"; return 1; }
    for (int i = 0; i != 60; ++i) Probe::advance(game);
    std::cout << "level " << game.level_name() << '\n';
    if (std::string_view(argv[3]) == "--scan") { Probe::scan(game); return 0; }
    const auto snapshot = temporary / "start.psv";
    game.save(snapshot);
    if (std::string_view(argv[3]) == "--crowd") {
        // The first N living enemies die at the same moment; physics step time while they die.
        const std::size_t count = argc > 4 ? std::size_t(std::atoi(argv[4])) : 8;
        std::vector<std::uint32_t> bots;
        for (const auto& e : game.entities_) {
            auto* a = e.alive && e.kind == 1 && e.handle != game.player_ ? game.actors_.find(e.handle) : nullptr;
            if (a) a->ai.enabled = false;
            if (a && a->alive && a->combat_state == 0 && bots.size() < count) bots.push_back(e.handle);
        }
        const float health = game.actors_.player()->health;
        for (const auto bot : bots) game.actors_.hurt(bot, 100000, game.player_);
        std::map<unsigned, std::pair<double, unsigned>> by_powered;
        double worst = 0;
        for (int i = 0; i != 8 * 60; ++i) {
            game.actors_.player()->health = health;
            const auto steps = game.ragdolls_->stats().steps;
            Probe::advance(game);
            const auto st = game.ragdolls_->stats();
            if (st.steps == steps) continue;
            auto& slot = by_powered[st.powered];
            slot.first += st.last_step_ms; ++slot.second;
            if (st.powered) worst = std::max(worst, st.last_step_ms);
        }
        for (const auto& [powered, sum] : by_powered)
            std::printf("crowd %zu: %u powered: mean step %.3f ms over %u updates\n", bots.size(), powered, sum.first / sum.second, sum.second);
        std::printf("crowd %zu: worst step while dying %.3f ms\n", bots.size(), worst);
        return 0;
    }
    if (std::string_view(argv[3]) == "--all") {
        // Every living enemy dies where it stands, each from the same snapshot.
        std::vector<std::uint32_t> bots;
        for (const auto& e : game.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != game.player_ ? game.actors_.find(e.handle) : nullptr;
            if (a && a->alive && a->combat_state == 0) bots.push_back(e.handle);
        }
        const std::uint32_t seed = argc > 4 ? std::uint32_t(std::atoi(argv[4])) : 0;
        for (const auto bot : bots) {
            game.load(snapshot);
            game.update(0, {});
            Probe::Site site;
            site.bot = bot;
            site.has_seed = seed != 0;
            site.seed = seed + bot;
            Probe::kill(game, site);
        }
        return 0;
    }
    for (int i = 3; i < argc; ++i) {
        Probe::Site site;
        float values[6]{};
        const int count = std::sscanf(argv[i], "%f,%f,%f,%f,%f,%f", &values[0], &values[1], &values[2], &values[3], &values[4], &values[5]);
        if (count < 3) { std::cerr << "bad site " << argv[i] << '\n'; return 2; }
        site.at = {values[0], values[1], values[2]};
        site.has_yaw = count >= 4; site.yaw = values[3];
        if (count >= 5) site.region = int(values[4]);
        site.has_seed = count >= 6; site.seed = std::uint32_t(values[5]);
        game.load(snapshot);
        game.update(0, {});
        Probe::kill(game, site);
    }
    return 0;
}
