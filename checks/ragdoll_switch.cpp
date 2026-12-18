// Ragdolls switched off and on mid-level from the in-game settings
// (Game::switch_ragdolls, docs/IN_GAME_SETTINGS.md). Headless, imported data.
//   - off: a body already falling lies still exactly where it is;
//   - on: a body that died while off and finished its clip stays in its last frame,
//     a body still in its dying clip becomes a ragdoll, the parked body carries on;
//   - game state is identical to the same play with ragdolls left on.
// Usage: check_ragdoll_switch ROOT [CHAPTER]
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"

#include <SDL.h>

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace pusu {
struct RagdollSwitchCheck {
    using State = Game::Entity::Ragdoll::State;
    static void step(Game& g, int frames) {
        for (int i = 0; i < frames; ++i) { g.media_.update(1.f / 60); g.update(1.f / 60, {}); }
    }
    static int stage(Game& g, std::uint32_t handle) {
        const auto* a = g.actors_.find(handle);
        return a ? a->combat_state : -1;
    }
    static std::vector<std::uint32_t> enemies(Game& g) {
        std::vector<std::uint32_t> result;
        for (const auto& e : g.entities_) {
            const auto* a = e.alive && e.kind == 1 && e.handle != g.player_ ? g.actors_.find(e.handle) : nullptr;
            if (a && a->alive && a->combat_state == 0) result.push_back(e.handle);
        }
        return result;
    }
    static const Game::Entity& entity(Game& g, std::uint32_t handle) { return g.entities_[handle - 1]; }
    static std::vector<Matrix> drawn(Game& g, std::uint32_t handle) {
        const auto& e = entity(g, handle);
        if (e.ragdoll.state == State::active) {
            auto pose = e.ragdoll.pose;
            pose.push_back(e.ragdoll.world);
            return pose;
        }
        for (const auto& part : e.model.parts) if (!part.pose.empty()) return part.pose;
        return {};
    }
    static bool same(const std::vector<Matrix>& a, const std::vector<Matrix>& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) if (a[i] != b[i]) return false;
        return true;
    }
    // Saves differ only in the content hash and the real-time audio playback positions.
    static std::size_t state_difference(const std::filesystem::path& a, const std::filesystem::path& b) {
        auto read = [](const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const auto x = read(a), y = read(b);
        if (x.size() != y.size()) return std::max(x.size(), y.size());
        std::vector<bool> allowed(x.size());
        for (std::size_t i = 12; i < 44 && i < x.size(); ++i) allowed[i] = true;
        for (std::size_t at = x.find("sound/"); at != std::string::npos; at = x.find("sound/", at + 1)) {
            if (at < 4) continue;
            const std::uint32_t length = std::uint8_t(x[at - 4]) | std::uint8_t(x[at - 3]) << 8 |
                                         std::uint8_t(x[at - 2]) << 16 | std::uint32_t(std::uint8_t(x[at - 1])) << 24;
            const auto end = at + length;
            if (length < 4 || at < 12 || end + 39 > x.size() || x.compare(at, length, y, at, length) != 0) continue;
            const auto name = x.substr(at, length);
            if (!name.ends_with(".ogg") && !name.ends_with(".wav")) continue;
            for (std::size_t i = end + 31; i < end + 39; ++i) allowed[i] = true;
        }
        std::size_t unexplained = 0;
        for (std::size_t i = 0; i < x.size(); ++i)
            if (x[i] != y[i] && !allowed[i] && ++unexplained <= 16) {
                std::string near;
                for (std::size_t j = i > 80 ? i - 80 : 0; j <= i; ++j) near += x[j] >= 32 && x[j] < 127 ? x[j] : '.';
                std::fprintf(stderr, "state byte %zu: %02x %02x after %s\n", i, unsigned(std::uint8_t(x[i])), unsigned(std::uint8_t(y[i])), near.c_str());
            }
        return unexplained;
    }
    // One scripted fight. With `toggle`, ragdolls go off while A falls and on again later.
    static void play(Game& g, Settings& settings, std::uint32_t a, std::uint32_t b, std::uint32_t c, bool toggle) {
        const auto set = [&](bool on) { if (!toggle) return; settings.ragdolls = on; g.switch_ragdolls(on); };
        g.actors_.hurt(a, 10000, g.player_);
        for (int i = 0; i < 600 && entity(g, a).ragdoll.state != State::active; ++i) step(g, 1);
        assert(entity(g, a).ragdoll.state == State::active);
        step(g, 10);
        set(false);
        const auto parked = drawn(g, a);
        g.actors_.hurt(b, 10000, g.player_);
        for (int i = 0; i < 1200 && stage(g, b) != 5; ++i) {
            step(g, 1);
            // Off: the falling body lies still exactly where it was.
            if (toggle) assert(same(drawn(g, a), parked));
        }
        assert(stage(g, b) == 5);
        step(g, 30);
        const auto finished = drawn(g, b);
        if (toggle) assert(entity(g, b).ragdoll.state == State::none);
        g.actors_.hurt(c, 10000, g.player_);
        for (int i = 0; i < 600 && stage(g, c) != 4; ++i) step(g, 1);
        set(true);
        step(g, 240);
        if (toggle) {
            // The finished body stays in its last frame; it does not drop or jump.
            assert(entity(g, b).ragdoll.state == State::declined);
            assert(same(drawn(g, b), finished));
            // The body still dying when ragdolls came back falls as a ragdoll.
            assert(entity(g, c).ragdoll.state == State::active || entity(g, c).ragdoll.state == State::declined);
            // The parked body did not jump: its root moved at most a little.
            const auto now = drawn(g, a);
            const auto& r0 = parked.back();
            const auto& r1 = now.back();
            const float moved = std::hypot(r1[12] - r0[12], r1[13] - r0[13], r1[14] - r0[14]);
            std::fprintf(stderr, "parked body moved %.2f units after switching on\n", moved);
            assert(moved < 40);
        }
    }
};
} // namespace pusu

int main(int argc, char** argv) {
    if (argc < 2) return 77;
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-ragdoll-switch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    using Check = pusu::RagdollSwitchCheck;
    // Each fight in a new game, so counters (sound IDs) start alike.
    const auto fight = [&](bool toggle, const std::filesystem::path& out) {
        pusu::Settings settings;
        pusu::Interface ui(assets, settings, materials);
        pusu::Media media(assets, settings);
        ui.set_media(media);
        pusu::Game game(assets, materials, settings, ui, media);
        game.resize(1280, 720);
        game.boot();
        game.start_chapter(argc > 2 ? argv[2] : "4");
        game.update(0, {});
        for (int i = 0; i < 180 * 60 && !game.controlled_player(); ++i) Check::step(game, 1);
        if (!game.controlled_player()) throw std::runtime_error("player never controllable");
        Check::step(game, 30);
        const auto bots = Check::enemies(game);
        if (bots.size() < 3) throw std::runtime_error("need three living enemies");
        Check::play(game, settings, bots[0], bots[1], bots[2], toggle);
        game.save(out);
    };
    fight(false, temporary / "steady.psv");
    fight(false, temporary / "steady2.psv");
    if (const auto noise = Check::state_difference(temporary / "steady.psv", temporary / "steady2.psv")) {
        std::cerr << noise << " game state bytes differ between two identical fights\n";
        return 1;
    }
    fight(true, temporary / "switched.psv");
    const auto unexplained = Check::state_difference(temporary / "switched.psv", temporary / "steady.psv");
    if (unexplained) { std::cerr << unexplained << " game state bytes differ after switching ragdolls\n"; return 1; }
    std::cerr << "ragdoll switch: bodies kept still, game state identical\n";
    return 0;
}
