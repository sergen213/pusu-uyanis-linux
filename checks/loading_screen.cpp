// Imported-data loading screen check (exit 77 without data).
// Every load shows the original's loading picture (004297f0) before anything else:
// a new level (0042edf0) and every save load (0042f3f0: OYUNA DEVAM, a load-menu
// slot, death + Enter, script checkpoint_load) present `<level>_<0..19>` at 0,
// before the renderer prepares the level and while the old scene is still live,
// then rising progress to 1. Private `_` checkpoints show no picture and keep
// the last game frame on screen. The picture
// changes nothing in the restored game: a save loaded with and without the
// loading callbacks writes the same bytes, and a rejected save leaves the live
// random sequence untouched.
#include <span>
#include "interface.hpp"
#include "resources.hpp"
#include "media.hpp"
#include "game.hpp"

#include <SDL.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace pusu {
struct LoadingScreenCheck {
    static void require(bool ok, const std::string& what) {
        if (!ok) throw std::runtime_error(what);
    }
    struct Event { char kind; std::string shader; float progress; bool level; bool keep{}; };
    struct Recorder {
        Game* game{};
        std::vector<Event> events;
        void attach(Game& g) {
            game = &g;
            g.set_loading_presenter(this,
                [](void* c, std::string_view shader, float progress) {
                    auto& r = *static_cast<Recorder*>(c);
                    r.events.push_back({'p', std::string(shader), progress, r.game->level_ != nullptr, r.game->loading_keeps_frame()});
                },
                [](void* c, const Level&, std::uint64_t, std::string_view shader) {
                    auto& r = *static_cast<Recorder*>(c);
                    r.events.push_back({'l', std::string(shader), 0, r.game->level_ != nullptr});
                },
                [](void* c, const RenderScene& scene, std::string_view) {
                    auto& r = *static_cast<Recorder*>(c);
                    r.events.push_back({'s', {}, 0, scene.level != nullptr});
                });
        }
    };
    static void step(Game& g, const GameInput& input = {}) {
        g.media_.update(1.f / 60);
        g.update(1.f / 60, input);
    }
    static bool picture_name(std::string_view shader, std::string_view level) {
        if (!shader.starts_with(level) || shader.size() <= level.size() + 1 || shader[level.size()] != '_') return false;
        const auto number = shader.substr(level.size() + 1);
        return number.size() <= 2 && number.find_first_not_of("0123456789") == number.npos && std::stoi(std::string(number)) < 20;
    }
    // One load as the original draws it.
    static void loaded_behind_picture(const Recorder& r, std::string_view level, bool old_scene_live, const char* what,
                                      const MaterialLibrary& materials, const Interface& ui) {
        const auto& e = r.events;
        require(!e.empty() && e.front().kind == 'p' && e.front().progress == 0,
                std::string(what) + ": the first thing drawn is not the loading picture at 0");
        require(e.front().level == old_scene_live, std::string(what) + ": the picture came after the new level was live");
        const auto shader = e.front().shader;
        require(picture_name(shader, level), std::string(what) + ": picture '" + shader + "' is not " + std::string(level) + "_0..19");
        require(materials.find(shader) != nullptr, std::string(what) + ": picture shader " + shader + " is undefined");
        const auto quads = ui.loading_quads(shader, 0, 1920, 1080);
        require(quads[0].shader == shader && quads[1].shader == "progress_bar_transparent" && quads[2].shader == "progress_bar",
                std::string(what) + ": the interface does not draw the picture and its bar");
        float last = -1;
        bool prepared_level = false, prepared_scene = false;
        for (const auto& event : e) {
            if (event.kind == 'p') {
                require(event.shader == shader && !event.keep, std::string(what) + ": the picture changed during the load");
                require(event.progress >= last, std::string(what) + ": progress went backwards");
                last = event.progress;
            }
            if (event.kind == 'l') { require(event.shader == shader && last < .9f, std::string(what) + ": level prepared outside the picture"); prepared_level = true; }
            if (event.kind == 's') { require(last == .9f, std::string(what) + ": scene prepared outside the picture"); prepared_scene = true; }
        }
        require(prepared_level && prepared_scene, std::string(what) + ": renderer level/scene preparation missing");
        require(last == 1 && e.back().kind == 'p', std::string(what) + ": the load did not end at 1 on the picture");
    }
    static std::string bytes(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }

    static void run(const std::filesystem::path& root, const std::filesystem::path& temporary) {
        AssetStore assets(root);
        MaterialLibrary materials(assets);
        Settings settings;
        Interface ui(assets, settings, materials);
        Media media(assets, settings);
        ui.set_media(media);
        Recorder r;
        // New level: chapter 2 from the chapter menu, then its first checkpoint.
        std::string checkpoint;
        {
            Game g(assets, materials, settings, ui, media);
            g.resize(1920, 1080);
            r.attach(g);
            g.boot();
            g.start_chapter("2");
            require(r.events.empty(), "start_chapter loaded inside the menu callback");
            g.update(0, {});
            loaded_behind_picture(r, "surlar_2", false, "new chapter", materials, ui);
            for (int i = 0; i < 180 * 60 && !g.controlled_player(); ++i) step(g);
            for (int i = 0; i != 90 && g.retry_checkpoint_.empty(); ++i) step(g);
            checkpoint = g.retry_checkpoint_;
            require(checkpoint == "surlar_2_0", "chapter 2 saved no first checkpoint");
            g.save_checkpoint("_loading_private");
        }
        const auto checkpoint_file = Game::checkpoint_path(checkpoint);
        require(std::filesystem::exists(checkpoint_file), "checkpoint file missing");

        Game g(assets, materials, settings, ui, media);
        g.resize(1920, 1080);
        r.events.clear();
        r.attach(g);
        g.boot();
        // OYUNA DEVAM from a fresh start: the menu closes, the load waits for the update.
        g.action({"oyuna_devam", {}, -1});
        require(r.events.empty() && !g.menu_ && g.pending_level_ == checkpoint && g.pending_checkpoint_,
                "OYUNA DEVAM did not queue the newest save");
        g.update(0, {});
        loaded_behind_picture(r, "surlar_2", false, "OYUNA DEVAM", materials, ui);
        require(g.level_name() == "surlar_2" && g.level_, "OYUNA DEVAM did not restore the level");
        // A load-menu slot over a running level.
        r.events.clear();
        g.action({"oyun_yukle_on_activate", {}, -1});
        g.action({"list_oyun_yukle_bolum", {}, -1});
        ui.set_selected_item("oyun_yukle", "list_oyun_yukle_checkpoint", 0);
        g.action({"list_oyun_yukle_checkpoint", {}, -1});
        g.action({"oyun_yukle_yukle", {}, -1});
        require(r.events.empty() && !g.menu_ && g.pending_level_ == checkpoint, "the load slot did not queue its save");
        g.update(0, {});
        loaded_behind_picture(r, "surlar_2", true, "OYUN YUKLE slot", materials, ui);
        // Death + Enter: the dying clip has ended (state 5), Enter retries.
        r.events.clear();
        g.actors_.player()->combat_state = 5;
        GameInput enter;
        enter.retry = true;
        step(g, enter);
        require(r.events.empty() && g.pending_level_ == checkpoint && g.pending_checkpoint_, "Enter did not queue the checkpoint");
        step(g);
        loaded_behind_picture(r, "surlar_2", true, "death retry", materials, ui);
        require(g.actors_.player() && g.actors_.player()->combat_state != 5, "retry did not restore a living player");
        // Script checkpoint_load of a private save: no picture, as 0042f65f.
        r.events.clear();
        g.queue_level("_loading_private", true, true);
        step(g);
        require(!r.events.empty(), "private checkpoint did not load");
        for (const auto& event : r.events)
            require(event.kind != 'p' || (event.shader.empty() && event.keep),
                    "private checkpoint did not keep the last game frame (0042f65f draws no picture)");
        require(!g.loading_keeps_frame(), "the private-load frame hold outlived the load");

        // The picture and early renderer preparation change nothing in the game.
        const auto restored = [&](bool callbacks, const std::filesystem::path& out) {
            Game fresh(assets, materials, settings, ui, media);
            fresh.resize(1920, 1080);
            Recorder recorder;
            if (callbacks) recorder.attach(fresh);
            fresh.boot();
            fresh.load_checkpoint(checkpoint_file);
            fresh.save(out);
            return bytes(out);
        };
        const auto plain = restored(false, temporary / "plain.psv");
        require(!plain.empty() && plain == restored(true, temporary / "shown.psv"),
                "loading with the picture restored a different game");
        // A rejected save leaves the live random sequence as it was.
        const auto sequence = g.actors_.random_state();
        const auto broken = temporary / "surlar_2_9.psv";
        { std::ofstream out(broken, std::ios::binary); out << "not a save"; }
        bool rejected = false;
        try { g.load_checkpoint(broken); } catch (const std::exception&) { rejected = true; }
        require(rejected && g.actors_.random_state() == sequence, "a rejected save changed the random sequence");
    }
};
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: check_loading_screen ROOT\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-loading-screen-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME", temporary.c_str(), 1); SDL_setenv("XDG_CONFIG_HOME", temporary.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { std::cerr << SDL_GetError() << '\n'; return 1; }
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    try {
        pusu::LoadingScreenCheck::run(argv[1], temporary);
    } catch (const std::exception& error) {
        std::cerr << "loading_screen: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
