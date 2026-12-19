// Headless cutscene camera regression on imported data. Each survey plays a level
// on a fixed 1/30 s clock, calls the authored cutscene functions that a level
// start does not reach, and requires every cinematic camera to be placed in open
// space: never the main camera's creation frame (the world origin), never inside
// a solid brush and never outside every visible BSP cluster.
#include <span>
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"
#include "scene_math.hpp"

#include <SDL.h>

#include <algorithm>
#include <optional>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
struct Step { std::uint32_t tick; std::string_view kind, name; std::uint32_t value; };
struct Survey { std::string_view name, chapter, load; std::uint32_t end; std::vector<Step> steps; };
// Authored shots that leave the visible BSP in the original data. `anm_cave_pass`
// flies camera_29 through the open gap under the white room's floating floor.
// The final demo places the player camera inside the wall behind its spawn, but
// shows it only under the authored opaque white screen (shd_parlak_ekran_20).
struct Allowed { std::string_view level, camera; };
constexpr Allowed allowed[]{{"beyaz_oda_askeri_us_1", "camera_29"}, {"bitis_demosu_2013", "player"}};

std::vector<Survey> surveys() {
    std::vector<Survey> result{
        {"surlar_1", "1", {}, 150000, {{95000, "svar", "butun_adamlar_oldu", 1}, {95100, "call", "aylin_tel_on_use", 0}}},
        {"surlar_2", "2", {}, 40000, {{8000, "call", "mistik_1_on_enter", 0}, {20000, "svar", "olu_adam_sayisi", 4},
                                      {20100, "call", "bot_surlar_2_6_on_dead", 0}}},
        {"surlar_3", "3", {}, 30000, {}},
        {"surlar_4", "4", {}, 40000, {{8000, "call", "level_end_on_enter", 0}}},
    };
    for (std::string_view chapter : {"5", "6", "7", "8", "9", "10", "11", "12", "13", "14"})
        result.push_back({chapter, chapter, {}, 30000, {}});
    for (std::string_view level : {"beyaz_oda", "beyaz_oda_2013", "beyaz_oda_askeri_us_1", "beyaz_oda_haydarpasa",
                                   "beyaz_oda_laboratuar", "beyaz_oda_magara_2", "beyaz_oda_surlar_3",
                                   "beyaz_odaya_gecis_surlar_3", "karadeniz", "bitis_demosu_2013"})
        result.push_back({level, "1", level, 30000, {}});
    return result;
}
}

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: check_cutscene_camera ORIGINAL_ASSET_ROOT [SURVEY...]\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-cutscene-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    std::vector<std::string_view> selected(argv + 2, argv + argc);
    int failures = 0, cinematic_frames = 0;
    for (const auto& survey : surveys()) {
        if (!selected.empty() && std::find(selected.begin(), selected.end(), survey.name) == selected.end()) continue;
        pusu::Settings settings;
        pusu::Interface ui(assets, settings, materials);
        pusu::Media media(assets, settings);
        ui.set_media(media);
        pusu::Game game(assets, materials, settings, ui, media);
        game.boot();
        game.start_chapter(survey.chapter);
        std::optional<std::uint32_t> origin; // Game tick of the first loaded update (the loading update itself adds no time).
        std::size_t next = 0;
        int frames = 0, bad = 0;
        if (!survey.load.empty()) game.queue_level(std::string(survey.load), true);
        for (int i = 0; i < 30 * 400; ++i) {
            game.update(1.f / 30, {});
            if (!game.level_ || !game.collision_) continue;
            if (!origin) origin = game.game_tick_;
            const auto now = game.game_tick_ - *origin;
            if (now >= survey.end) break;
            while (next < survey.steps.size() && survey.steps[next].tick <= now) {
                const auto& step = survey.steps[next++];
                if (step.kind == "svar") game.host_svar_word(std::string(step.name), step.value, 0);
                else if (!game.runtime_.contains(step.name)) throw std::runtime_error("Missing cutscene function");
                else game.runtime_.invoke(step.name);
            }
            if (!game.cinematic_ && !game.selected_camera_) continue;
            ++frames;
            const auto camera = game.selected_camera_ ? game.entity(game.selected_camera_).name : std::string("player");
            const bool exempt = std::any_of(std::begin(allowed), std::end(allowed), [&](const Allowed& a) {
                return a.level == game.level_name() && a.camera == camera;
            });
            const auto eye = game.view().position;
            // The renderer draws Game::frame().camera; smoothing between movement polls never touches a cinematic.
            const auto drawn = game.frame().camera;
            if (drawn.view != game.view().view || drawn.frame0 != game.view().frame0) {
                if (bad++ < 5) std::cerr << survey.name << " t=" << now << "ms drawn camera differs from " << camera << '\n';
                continue;
            }
            const auto leaf = game.collision_->leaf_at(eye);
            const int cluster = game.collision_->level().leaves.at(std::size_t(leaf)).cluster;
            const bool unplaced = eye.x == 0 && eye.y == 0 && eye.z == 0;
            const bool solid = (game.collision_->point_contents(eye) & 1) != 0;
            if (unplaced || (!exempt && (solid || cluster < 0))) {
                if (bad++ < 5)
                    std::cerr << survey.name << ' ' << game.level_name() << " t=" << now << "ms camera=" << camera
                              << " eye=" << eye.x << ',' << eye.y << ',' << eye.z << " cluster=" << cluster
                              << (unplaced ? " unplaced" : "") << (solid ? " solid" : "") << '\n';
            }
        }
        if (next != survey.steps.size()) { std::cerr << survey.name << ": plan did not run\n"; ++failures; }
        // The Surlar surveys must reach their authored cutscenes; other openings may start in play.
        if (!frames && survey.name.starts_with("surlar")) { std::cerr << survey.name << ": no cinematic frames\n"; ++failures; }
        std::cout << survey.name << ": " << frames << " cinematic frames, " << bad << " bad\n";
        cinematic_frames += frames;
        failures += bad != 0;
    }
    std::cout << cinematic_frames << " cinematic frames checked, " << failures << " failing surveys\n";
    return failures ? 1 : 0;
}
