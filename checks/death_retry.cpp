// Imported-data death and retry check (exit 77 without data).
// Chapter 2 started like the chapter menu; the player stands in front of the
// first enemy, whose AI shoots it dead (no scripted health or state writes).
// While the dying clip plays, Enter does nothing and no prompt is drawn. Once
// it ends, the original's two prompt lines (004555c8) are drawn centred over the
// death camera; releasing Enter then reloads the last checkpoint (004582dc).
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
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace pusu {
struct DeathRetryCheck {
    static void require(bool ok, const char* what) {
        if (!ok) throw std::runtime_error(what);
    }
    static void step(Game& g, const GameInput& input = {}) {
        g.media_.update(1.f / 60);
        g.update(1.f / 60, input);
    }
    static int state(const Game& g) {
        const auto* p = g.actors_.find(g.player_);
        return p ? p->combat_state : -1;
    }
    static float ground(Game& g, Vec3 p, float up, float down) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        return t.hit && t.fraction > 0 ? t.end.z : NAN;
    }
    // The player stands in the open, in sight of the enemy bot_surlar_2_0.
    static void face_enemy(Game& g) {
        const Game::Entity* enemy = nullptr;
        for (const auto& e : g.entities_)
            if (e.alive && e.kind == 1 && e.name == "bot_surlar_2_0") enemy = &e;
        require(enemy && g.actors_.find(enemy->handle) && g.actors_.find(enemy->handle)->alive, "bot_surlar_2_0 missing");
        const Vec3 at = g.actors_.find(enemy->handle)->position;
        const float floor = ground(g, at, 10, 300);
        const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
        auto* player = g.actors_.player();
        const float offset = player->position.z - ground(g, player->position, 0, 400);
        for (int i = 0; i != 16; ++i) {
            const float a = float(i) * 0.3926991f;
            const Vec3 q{at.x + std::cos(a) * 300, at.y + std::sin(a) * 300, floor + 200};
            const float h = ground(g, q, 0, 500);
            if (std::isnan(h) || std::fabs(h - floor) > 150) continue;
            if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, hull, 0x200).hit) continue;
            if (g.collision_->trace({q.x, q.y, h + 60}, {at.x, at.y, floor + 60}, Bounds{}, 0x200).hit) continue;
            g.actors_.set_position(g.player_, {q.x, q.y, h + (std::isnan(offset) ? 40.f : offset)});
            return;
        }
        throw std::runtime_error("no open place in sight of bot_surlar_2_0");
    }
    // One drawn prompt line: the glyph run at height y, left to right.
    static bool prompt_line(const Interface& ui, float y, std::string_view text) {
        std::vector<const InterfaceQuad*> run;
        for (const auto& q : ui.quads_)
            if (q.font_atlas && q.rect.y == y) run.push_back(&q);
        std::sort(run.begin(), run.end(), [](auto* a, auto* b) { return a->rect.x < b->rect.x; });
        std::size_t next = 0;
        for (const unsigned char c : text) {
            if (c == ' ') {
                if (next < run.size() && ui.matches_glyph(*run[next], c)) ++next;
                continue;
            }
            if (next >= run.size() || !ui.matches_glyph(*run[next], c) ||
                run[next]->color != std::array<float, 4>{1, 1, 1, 1})
                return false;
            ++next;
        }
        if (next != run.size() || run.empty()) return false;
        // Centred on the 1024-unit canvas, as 004555c8 centres it on the screen.
        const float left = run.front()->rect.x, right = run.back()->rect.x + run.back()->rect.width;
        return std::fabs((left + right) - 1024) <= 24;
    }
    static constexpr std::string_view enter_line = "Son kay\xfdt noktan\xfdzdan devam etmek i\xe7in ENTER";
    static constexpr std::string_view escape_line = "Men\xfcye d\xf6nmek i\xe7in ESC tu\xfeuna bas\xfdn";
    static bool prompt(const Interface& ui) { return prompt_line(ui, 374, enter_line) && prompt_line(ui, 394, escape_line); }
    static bool any_prompt(const Interface& ui) {
        return std::any_of(ui.quads_.begin(), ui.quads_.end(), [](const InterfaceQuad& q) {
            return q.font_atlas && (q.rect.y == 374 || q.rect.y == 394);
        });
    }

    static void run(Game& g, Interface& ui) {
        g.boot();
        g.start_chapter("2");
        g.update(0, {});
        for (int i = 0; i < 180 * 60 && !g.controlled_player(); ++i) step(g);
        require(g.controlled_player() && g.level_name() == "surlar_2", "chapter 2 never became playable");
        for (int i = 0; i != 90 && g.retry_checkpoint_.empty(); ++i) step(g);
        const std::string checkpoint = g.retry_checkpoint_;
        require(checkpoint == "surlar_2_0", "chapter 2 saved no first checkpoint");
        face_enemy(g);
        const float start_health = g.actors_.player()->health;
        require(!any_prompt(ui), "death prompt drawn while alive");
        // The enemy's AI fires until the player dies.
        for (int i = 0; i < 60 * 60 && state(g) != 4 && state(g) != 5; ++i) step(g);
        require(state(g) == 4, "the enemy never killed the player");
        require(start_health > 0 && g.actors_.find(g.player_)->health == 0, "death without lethal damage");
        // Dying clip: no prompt, Enter is ignored (004582dc tests state 5 only).
        for (int i = 0; i != 30; ++i) step(g);
        require(state(g) == 4 && !any_prompt(ui), "prompt drawn during the dying clip");
        GameInput enter;
        enter.retry = true;
        step(g, enter);
        require(g.pending_level_.empty() && state(g) == 4, "Enter retried before the dying clip ended");
        for (int i = 0; i < 20 * 60 && state(g) == 4; ++i) step(g);
        require(state(g) == 5, "the dying clip never ended");
        step(g);
        require(prompt(ui), "no death prompt after the dying clip");
        // The prompt stays until the player answers.
        for (int i = 0; i != 300; ++i) step(g);
        require(state(g) == 5 && prompt(ui) && g.level_name() == "surlar_2", "death screen changed without input");
        step(g, enter);
        require(g.pending_level_ == checkpoint, "Enter did not queue the last checkpoint");
        for (int i = 0; i < 60 && !g.pending_level_.empty(); ++i) step(g);
        step(g);
        const auto* player = g.actors_.find(g.player_);
        require(g.pending_level_.empty() && g.level_name() == "surlar_2" && g.retry_checkpoint_ == checkpoint &&
                player && player->alive && player->health > 0 && state(g) != 4 && state(g) != 5,
                "the checkpoint did not reload a living player");
        require(!any_prompt(ui), "death prompt left over after the reload");
    }
};
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: check_death_retry ROOT\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-death-retry-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    try {
        pusu::AssetStore assets(argv[1]);
        pusu::MaterialLibrary materials(assets);
        pusu::Settings settings;
        pusu::Interface ui(assets, settings, materials);
        pusu::Media media(assets, settings);
        ui.set_media(media);
        pusu::Game game(assets, materials, settings, ui, media);
        game.resize(1920, 1080);
        pusu::DeathRetryCheck::run(game, ui);
    } catch (const std::exception& error) {
        std::cerr << "death_retry: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
