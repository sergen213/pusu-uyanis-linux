// Headless camera smoothness regression on imported data (chapter 2). A constant scripted mouse
// turn at 60, 144 and 240 frames per second must turn the drawn view (Game::frame().camera) by the same
// angle every frame: the drawn yaw step's coefficient of variation must stay under a bound. The
// movement polls still run at 30 Hz; drawing between them must not change the game, so the same
// run with the presentation off must keep identical logical views, random state, actors and camera
// state. (Save files also hold real-time audio positions, so they are not compared byte for byte.)
// After a load at rest the drawn view equals the loaded one, and a dead player keeps the original death camera.
#include <span>
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"
#include "scene_math.hpp"

#include <SDL.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr double counts_per_second = 300; // ~97 degrees per second at the default sensitivity
constexpr double cv_bound = 0.15, peak_bound = 1.5;

double yaw(const pusu::RenderCamera& camera) {
    // The view looks along -column two of the logical camera basis.
    return std::atan2(-double(camera.frame0[9]), -double(camera.frame0[8])) * 180 / M_PI;
}

struct Run { std::vector<double> drawn; std::vector<pusu::Matrix> logical; std::uint32_t random{}; std::vector<float> state;
             double slowest_update_ms{}; };

Run turn(pusu::Game& game, const std::filesystem::path& snapshot, int hz) {
    Run run;
    game.load(snapshot);
    game.update(0, {});
    const float counts = float(counts_per_second / hz);
    for (int i = 0; i < 2 * hz; ++i) {
        pusu::GameInput input;
        input.mouse_x = counts;
        game.media_.update(1.f / hz);
        const auto start = std::chrono::steady_clock::now();
        game.update(1.f / hz, input);
        run.slowest_update_ms = std::max(run.slowest_update_ms,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        if (!game.controlled_player()) throw std::runtime_error("player lost control during the turn");
        run.drawn.push_back(yaw(game.frame().camera));
        run.logical.push_back(game.view().view);
    }
    run.random = game.actors_.random_state();
    for (const auto& actor : game.actors_.actors()) {
        run.state.insert(run.state.end(), actor.orientation.begin(), actor.orientation.end());
        run.state.insert(run.state.end(), {actor.position.x, actor.position.y, actor.position.z,
                                           actor.previous_position.x, actor.previous_position.y, actor.previous_position.z});
        const auto& c = actor.player_camera;
        run.state.insert(run.state.end(), c.world.begin(), c.world.end());
        run.state.insert(run.state.end(), {c.pitch, c.distance, c.distance_anchor, float(c.near)});
    }
    for (const auto& sample : game.actors_.mouse_state_.samples) run.state.insert(run.state.end(), {sample.x, sample.y});
    return run;
}

// Presentation off must leave every logical result unchanged (only built with the switch).
template<class G> bool same_game(G& game, const std::filesystem::path& snapshot, const Run& smooth, int hz) {
    if constexpr (requires { game.smooth_presentation_; }) {
        game.smooth_presentation_ = false;
        const auto plain = turn(game, snapshot, hz);
        game.smooth_presentation_ = true;
        const bool same = plain.logical == smooth.logical && plain.random == smooth.random && plain.state == smooth.state;
        std::cout << hz << " Hz presentation off: same logical views " << (plain.logical == smooth.logical)
                  << ", random " << (plain.random == smooth.random) << ", actor/camera/mouse state "
                  << (plain.state == smooth.state) << '\n';
        return same;
    } else {
        std::cout << hz << " Hz presentation switch unavailable in this build\n";
        return true;
    }
}
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: check_camera_smooth ORIGINAL_ASSET_ROOT [CHAPTER]\n"; return 2; }
    const std::string chapter = argc > 2 ? argv[2] : "2";
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-camera-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    pusu::Settings settings;
    pusu::Interface ui(assets, settings, materials);
    pusu::Media media(assets, settings);
    ui.set_media(media);
    pusu::Game game(assets, materials, settings, ui, media);
    game.boot();
    game.start_chapter(chapter);
    int controlled = 0;
    for (int i = 0; i < 30 * 300 && controlled < 60; ++i) {
        game.media_.update(1.f / 30);
        game.update(1.f / 30, {});
        controlled = game.controlled_player() ? controlled + 1 : 0;
    }
    if (controlled < 60) { std::cerr << "chapter " << chapter << " never gave control\n"; return 1; }
    const auto snapshot = temporary / "start.psv";
    game.save(snapshot);
    bool ok = true;
    for (int hz : {60, 144, 240}) {
        const auto run = turn(game, snapshot, hz);
        // Skip the first half second: the original ten-sample mouse filter is still filling.
        std::vector<double> steps;
        for (std::size_t i = std::size_t(hz / 2) + 1; i < run.drawn.size(); ++i) {
            double d = run.drawn[i - 1] - run.drawn[i];
            d -= 360 * std::round(d / 360);
            steps.push_back(d);
        }
        double mean = 0, peak = 0, sd = 0;
        for (double s : steps) { mean += s; peak = std::max(peak, std::abs(s)); }
        mean /= double(steps.size());
        for (double s : steps) sd += (s - mean) * (s - mean);
        sd = std::sqrt(sd / double(steps.size()));
        const double cv = sd / std::abs(mean), ratio = peak / std::abs(mean);
        std::cout << hz << " Hz drawn yaw: " << mean * hz << " deg/s, step cv " << cv << ", largest step / mean "
                  << ratio << " (bounds " << cv_bound << ", " << peak_bound << "), slowest update "
                  << run.slowest_update_ms << " ms\n";
        ok &= std::abs(mean) > 0 && cv < cv_bound && ratio < peak_bound;
        ok &= same_game(game, snapshot, run, hz);
    }
    // After a load with the mouse at rest the drawn view is the loaded one.
    game.load(snapshot);
    game.update(0, {});
    double load_error = 0;
    for (int i = 0; i < 30; ++i) {
        game.media_.update(1.f / 60);
        game.update(1.f / 60, {});
        double d = yaw(game.frame().camera) - yaw(game.view());
        load_error = std::max(load_error, std::abs(d - 360 * std::round(d / 360)));
    }
    std::cout << "after load: largest drawn/logical yaw difference " << load_error << " deg\n";
    ok &= load_error < 1e-4;
    // A dead player shows the original death camera, even while the mouse moves.
    game.load(snapshot);
    game.update(0, {});
    game.actors_.hurt(game.player_, 100000);
    int death_differs = 0;
    for (int i = 0; i < 120; ++i) {
        pusu::GameInput input;
        input.mouse_x = 5;
        game.media_.update(1.f / 60);
        game.update(1.f / 60, input);
        death_differs += game.frame().camera.view != game.view().view;
    }
    std::cout << "death: " << death_differs << " of 120 frames drawn differently from the death camera\n";
    ok &= death_differs == 0;
    std::cout << (ok ? "camera turn smooth" : "camera turn NOT smooth or presentation changed the game") << '\n';
    return ok ? 0 : 1;
}
