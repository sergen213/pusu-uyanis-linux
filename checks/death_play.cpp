// Headless real-play death probe on imported data. The player stands where the
// game put it (or next to the nearest living enemy with --near), the AI runs and
// shoots; the probe logs every change of the player's death state, the retry
// checkpoint and the gates of the retry branch in Game::update, then releases
// Enter (GameInput::retry for one update) at the chosen moments and reports
// whether the checkpoint reloads.
//
//   check_death_play ROOT SOURCE [--rate 60|240|fg] [--near] [--kill] [--enter MS ...]
//
// SOURCE: a chapter (1-14 or a level ID, started like the menu's new game), a
// .psv checkpoint (loaded like the load menu) or "new" (Game::new_game()).
// --kill: if the AI has not killed the player after 90 s, apply its lethal hurt
// directly (same ActorRuntime::hurt path as a bullet).
// --enter MS: release Enter MS milliseconds after the death (repeatable).
// Runs with dummy video and audio; no GPU, no window.
#include <span>
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"
#include "scene_math.hpp"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace pusu {
struct DeathPlayProbe {
    struct Pace {
        std::string mode;
        std::uint32_t seed = 12345;
        float next() {
            if (mode == "240") return 1.f / 240;
            if (mode == "fg") {
                seed = seed * 1664525u + 1013904223u;
                const float r = float(seed >> 8) / float(1u << 24);
                seed = seed * 1664525u + 1013904223u;
                if ((seed >> 24) < 4) return .025f + .02f * r;
                return .0069f + .0071f * r;
            }
            return 1.f / 60;
        }
    };
    static void advance(Game& g, const GameInput& input, float dt) {
        g.media_.update(dt);
        g.update(dt, input);
    }
    static bool clear(Game& g, Vec3 a, Vec3 b) { return !g.collision_->trace(a, b, Bounds{}, 0x200).hit; }
    static float ground(Game& g, Vec3 p, float up, float down) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        return t.hit && t.fraction > 0 ? t.end.z : NAN;
    }
    // Stand in the open, 250-500 units from the nearest living enemy, in its line of sight.
    static bool place_near(Game& g) {
        auto* player = g.actors_.player();
        std::uint32_t best = 0; float distance = 1e30f;
        for (const auto& e : g.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
            if (!a || !a->alive || e.name.rfind("bot_surlar_", 0) != 0) continue;
            const float d = length(a->position - player->position);
            if (d < distance) { distance = d; best = e.handle; }
        }
        if (!best) return false;
        const Vec3 enemy = g.actors_.find(best)->position;
        const float floor = ground(g, enemy, 10, 300);
        if (std::isnan(floor)) return false;
        const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
        for (float d : {300.f, 420.f, 520.f, 220.f})
            for (int i = 0; i != 16; ++i) {
                const float an = float(i) * 0.3926991f;
                const Vec3 q{enemy.x + std::cos(an) * d, enemy.y + std::sin(an) * d, floor + 200};
                const float h = ground(g, q, 0, 500);
                if (std::isnan(h) || std::fabs(h - floor) > 150) continue;
                if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, hull, 0x200).hit) continue;
                if (!clear(g, {q.x, q.y, h + 60}, {enemy.x, enemy.y, floor + 60})) continue;
                const float offset = player->position.z - ground(g, player->position, 0, 400);
                g.actors_.set_position(g.player_, {q.x, q.y, h + (std::isnan(offset) ? 40.f : offset)});
                std::fprintf(stderr, "placed near %u %s at %.0f,%.0f,%.0f distance %.0f\n", best,
                             g.entities_[best - 1].name.c_str(), q.x, q.y, h, d);
                return true;
            }
        return false;
    }
    static void state(Game& g, const char* tag) {
        const auto* p = g.actors_.find(g.player_);
        const auto c = p ? g.animation_controller(g.player_, 0) : ActorAnimationController{};
        std::fprintf(stderr, "%s tick %u level %s retry '%s' menu %d processing %d input %d cinematic %d camera %u blocked %d "
                     "pending '%s' state %d health %.1f alive %d clip %.*s status %u mode %u start %u duration %u\n",
                     tag, g.game_tick_, std::string(g.level_name()).c_str(), g.retry_checkpoint_.c_str(), int(g.menu_),
                     int(g.processing_), int(g.input_processing_), int(g.cinematic_), unsigned(g.selected_camera_),
                     int(g.camera_blocked_), g.pending_level_.c_str(), p ? p->combat_state : -1, p ? p->health : -1.f,
                     p ? int(p->alive) : -1, int(c.clip.size()), c.clip.data(), c.status, c.mode, c.start_tick, c.duration_ms);
    }
};
}

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: check_death_play ROOT SOURCE [--rate 60|240|fg] [--near] [--kill] [--enter MS ...]\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-death-play-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    std::string rate = "60"; bool near = false, kill = false; std::vector<int> enters;
    for (int i = 3; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--rate" && i + 1 < argc) rate = argv[++i];
        else if (a == "--near") near = true;
        else if (a == "--kill") kill = true;
        else if (a == "--enter" && i + 1 < argc) enters.push_back(std::stoi(argv[++i]));
        else { std::cerr << "unknown option " << a << '\n'; return 2; }
    }
    if (enters.empty()) enters = {500, 1500, 3000, 6000, 10000};
    std::sort(enters.begin(), enters.end());
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    pusu::Settings settings;
    pusu::Interface ui(assets, settings, materials);
    pusu::Media media(assets, settings);
    ui.set_media(media);
    pusu::Game game(assets, materials, settings, ui, media);
    game.resize(3840, 2160);
    using Probe = pusu::DeathPlayProbe;
    Probe::Pace pace{rate};
    game.boot();
    const std::string source = argv[2];
    if (source.ends_with(".psv")) {
        // As the load menu: oyun_yukle_yukle -> load_named_checkpoint of a slot in the save folder.
        std::filesystem::create_directories(pusu::user_data_directory() / "save");
        const auto target = pusu::user_data_directory() / "save" / std::filesystem::path(source).filename();
        std::filesystem::copy_file(source, target, std::filesystem::copy_options::overwrite_existing);
        game.load_named_checkpoint(target.stem().string());
        game.menu_ = false; game.interface_.hide_menu();
    } else if (source == "new") {
        game.new_game();
    } else {
        game.start_chapter(source);
    }
    game.update(0, {});
    for (int i = 0; i < 240 * 240 && !game.controlled_player(); ++i) Probe::advance(game, {}, pace.next());
    if (!game.controlled_player()) { Probe::state(game, "never-controllable"); return 1; }
    Probe::state(game, "controllable");
    if (near && !Probe::place_near(game)) std::fprintf(stderr, "no place near an enemy\n");
    int last_state = -2; std::string last_level, last_retry; bool last_processing = true, last_input = true;
    std::uint32_t death_tick = 0, begin = game.game_tick_, state5_tick = 0;
    std::size_t next_enter = 0; bool reloaded = false, forced = false;
    for (int frame = 0; frame < 240 * 400; ++frame) {
        const auto* p = game.actors_.find(game.player_);
        const int s = p ? p->combat_state : -1;
        if (s != last_state || last_level != game.level_name() || last_retry != game.retry_checkpoint_ ||
            last_processing != game.processing_ || last_input != game.input_processing_) {
            Probe::state(game, "change");
            last_state = s; last_level = game.level_name(); last_retry = game.retry_checkpoint_;
            last_processing = game.processing_; last_input = game.input_processing_;
        }
        if (!death_tick && p && (s == 4 || s == 5)) { death_tick = game.game_tick_; Probe::state(game, "death"); }
        if (death_tick && s == 5 && !state5_tick) { state5_tick = game.game_tick_; std::fprintf(stderr, "clip-ended after %u ms\n", state5_tick - death_tick); }
        if (!death_tick && kill && !forced && game.game_tick_ - begin > 90000 && p) {
            std::fprintf(stderr, "ai did not kill the player in 90 s: lethal hurt\n");
            game.actors_.hurt(game.player_, p->health + 1, 0);
            forced = true;
        }
        if (!death_tick && game.game_tick_ - begin > 180000) { Probe::state(game, "alive-after-180s"); return 3; }
        pusu::GameInput input{};
        if (death_tick && next_enter < enters.size() && game.game_tick_ - death_tick >= std::uint32_t(enters[next_enter])) {
            input.retry = true;
            Probe::state(game, ("enter+" + std::to_string(enters[next_enter])).c_str());
            ++next_enter;
        }
        const auto before = game.level_name();
        Probe::advance(game, input, pace.next());
        if (input.retry) Probe::state(game, "after-enter");
        if (death_tick && game.pending_level_.empty() && !reloaded) {
            const auto* q = game.actors_.find(game.player_);
            if (q && q->combat_state != 4 && q->combat_state != 5) {
                reloaded = true;
                Probe::state(game, "reloaded");
                std::fprintf(stderr, "result reloaded %u ms after death\n", game.game_tick_ - death_tick);
                return 0;
            }
        }
        if (death_tick && next_enter == enters.size() && game.game_tick_ - death_tick > std::uint32_t(enters.back()) + 3000) break;
    }
    Probe::state(game, "end");
    std::fprintf(stderr, "result no-reload\n");
    return 4;
}
