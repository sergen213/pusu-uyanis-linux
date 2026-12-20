// Imported-data first-use check (exit 77 without data): every texture play shows must be loaded during the
// loading screen. The loading callbacks record what the renderers load there (the scene they prepare, the
// level's shaders, Game::preload() and Interface::preload_quads()); afterwards every drawn object,
// particle and HUD quad must use only those textures, every drawn model must be one the renderer was given
// then (the prepared scene or Game::preload().meshes), and no sound may be decoded in play except material
// hits and footsteps (Game::preload_sounds runs in the same callback). Exercised: idle play after a load, the first shot of the
// magnum, CZ75 and uzi, a weapon drop, the first hit and death (an enemy's AI shoots the player), Enter
// retry, a dropped-weapon pickup, and a barrel explosion.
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
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>

namespace pusu {
struct FirstUseCheck {
    Game& g;
    Interface& ui;
    const MaterialLibrary& materials;
    std::set<std::string> loaded;          // texture keys the renderers hold after the last load
    std::map<std::string, std::string> late; // texture key -> event and material that first needed it
    std::set<const Mesh*> meshes;            // models the renderer holds after the last load
    std::map<std::string, std::string> late_meshes; // model -> event that first drew it
    std::set<std::string> decoded;           // sounds decoded after the last load's preparation
    std::map<std::string, std::string> late_sounds; // sound -> event that decoded it in play
    std::size_t decoded_count = 0;
    std::string event = "load";
    int preparations = 0;

    static void require(bool ok, const std::string& what) {
        if (!ok) throw std::runtime_error(what);
    }
    // The renderers' image identity: case-insensitive, either slash, extension optional, plus the
    // material's picmip and compression (one texture can be loaded once per combination).
    static std::string key(std::string_view name, const Material& m) {
        std::string k;
        for (char c : name) k += c == '\\' ? '/' : char(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (const auto dot = k.rfind('.'); dot != k.npos && (k.rfind('/') == k.npos || dot > k.rfind('/'))) k.resize(dot);
        if (k == "$whiteimage" || k == "whiteimage" || k == "yellowimage") return k;
        return k + (m.picmip ? "|picmip" : "") + (m.compression ? "|compressed" : "");
    }
    template <class F> static void textures(const Material& m, F&& each) {
        for (const auto& pass : m.passes) {
            if (pass.texture.kind == MaterialTextureKind::image && !pass.texture.image.empty()) each(key(pass.texture.image, m));
            if (pass.animation) for (const auto& frame : pass.animation->frames) each(key(frame, m));
        }
    }
    // Same lookup as both renderers: the epoch's constructed instance, else the context's resolution.
    const Material& material(std::string_view name, bool object_context) const {
        if (const auto* m = materials.find_instance(name)) return *m;
        return materials.resolve(name, object_context);
    }
    static bool built_in(std::string_view k) { return k == "$whiteimage" || k == "whiteimage" || k == "yellowimage"; }
    void hold(const Material& m) { textures(m, [&](std::string k) { loaded.insert(std::move(k)); }); }
    void use(const Material& m) {
        textures(m, [&](std::string k) {
            if (built_in(k) || loaded.contains(k) || late.contains(k)) return;
            late.emplace(std::move(k), event + " (material " + m.name + ")");
        });
    }
    // Game::set_loading_presenter's scene preparer, in the order game_main runs it.
    static void prepared(void* context, const RenderScene& scene, std::string_view) {
        auto& c = *static_cast<FirstUseCheck*>(context);
        ++c.preparations;
        c.loaded.clear();
        c.meshes.clear();
        if (scene.level) for (const auto& shader : scene.level->shaders) c.hold(c.material(shader.name, false));
        for (const auto& object : scene.objects) {
            c.hold(object.material_override ? *object.material_override : c.material(object.material, true));
            if (object.mesh) c.meshes.insert(object.mesh);
        }
        for (const auto& particle : scene.particles) c.hold(c.material(particle.material, true));
        const auto preload = c.g.preload();
        for (const auto* m : preload.materials) c.hold(*m);
        c.meshes.insert(preload.meshes.begin(), preload.meshes.end());
        for (const auto& q : c.ui.preload_quads())
            if (!q.font_atlas && !q.shader.empty()) c.hold(c.material(q.shader, q.shader.find("textures") != q.shader.npos));
        c.g.preload_sounds();
        const auto sounds = c.g.media_.decoded_sounds();
        c.decoded = {sounds.begin(), sounds.end()};
        c.decoded_count = sounds.size();
    }
    void observe() {
        if (g.load_pending()) return;
        if (g.media_.decoded_sound_count() != decoded_count) {
            for (auto& path : g.media_.decoded_sounds()) {
                if (decoded.contains(path)) continue;
                // Material hits and footsteps stay on first use: one short clip each, about a millisecond.
                if (!path.starts_with("sound/material/")) late_sounds.emplace(path, event);
                decoded.insert(std::move(path));
            }
            decoded_count = decoded.size();
        }
        const auto scene = g.frame();
        for (const auto& object : scene.objects) {
            use(object.material_override ? *object.material_override : material(object.material, true));
            // Generated geometry (decals, projected shadows) is rebuilt on the CPU and never uploaded once.
            if (object.mesh && !object.geometry_generation && !meshes.contains(object.mesh)) {
                meshes.insert(object.mesh);
                late_meshes.emplace(std::string(object.material) + " model", event);
            }
        }
        for (const auto& particle : scene.particles) use(material(particle.material, true));
        for (const auto& q : ui.draw_data())
            if (!q.font_atlas && !q.shader.empty()) use(material(q.shader, q.shader.find("textures") != q.shader.npos));
    }
    void step(const GameInput& input = {}) {
        g.media_.update(1.f / 60);
        g.update(1.f / 60, input);
        observe();
    }
    void idle(int frames) { for (int i = 0; i != frames; ++i) step(); }
    // Keys act on release, sampled at the game's fixed tick: hold a few frames, then let go.
    void press(const GameInput& key) {
        for (int i = 0; i != 6; ++i) step(key);
        step();
    }
    ActorState& player() {
        auto* p = g.actors_.find(g.player_);
        require(p != nullptr, "no player");
        return *p;
    }
    void enter(const char* chapter) {
        event = std::string("chapter ") + chapter + " load";
        const int before = preparations;
        g.start_chapter(chapter);
        g.update(0, {});
        for (int i = 0; i < 180 * 60 && !g.controlled_player(); ++i) step();
        require(g.controlled_player() && preparations > before, std::string("chapter ") + chapter + " never became playable");
        event = std::string("chapter ") + chapter + " idle play";
        idle(5 * 60);
    }
    // Three bursts with the selected weapon; it must really fire.
    void fire(const char* weapon, WeaponKind kind) {
        event = std::string("first ") + weapon + " shot";
        for (int i = 0; i < 120 && player().weapon != kind; ++i) step();
        require(player().weapon == kind, std::string(weapon) + " never became the selected weapon");
        idle(60); // the draw animation
        if (player().weapons[std::size_t(kind)].magazine == 0) { // a weapon granted while armed comes empty
            GameInput reload;
            reload.reload = true;
            press(reload);
            idle(3 * 60);
        }
        int shots = 0;
        for (int burst = 0; burst != 3; ++burst) {
            GameInput trigger;
            trigger.fire = true;
            const int before = player().weapons[std::size_t(kind)].magazine;
            for (int i = 0; i != 12; ++i) step(trigger);
            shots += player().weapons[std::size_t(kind)].magazine < before;
            idle(40);
        }
        require(shots >= 2, std::string(weapon) + " fired " + std::to_string(shots) + " of three bursts (state " +
                std::to_string(state()) + ", magazine " + std::to_string(player().weapons[std::size_t(kind)].magazine) +
                ", posture " + std::to_string(player().posture_state) + ")");
        idle(60); // smoke, shells and impact debris settle
    }
    void weapons() {
        fire("magnum", WeaponKind::magnum);
        event = "weapon drop";
        GameInput drop;
        drop.drop_weapon = true;
        press(drop);
        idle(3 * 60);
        require(player().weapon_slots[0] == WeaponKind::none, "the magnum was not dropped");
        g.actors_.grant_weapon(g.player_, WeaponKind::cz75, 200);
        fire("CZ75", WeaponKind::cz75);
        g.actors_.grant_weapon(g.player_, WeaponKind::uzi, 200);
        event = "first uzi shot";
        GameInput rifle;
        rifle.rifle = true;
        press(rifle);
        fire("uzi", WeaponKind::uzi);
    }
    float ground(Vec3 p, float up, float down) {
        const auto t = g.collision_->trace({p.x, p.y, p.z + up}, {p.x, p.y, p.z - down}, Bounds{}, 0x200);
        return t.hit && t.fraction > 0 ? t.end.z : NAN;
    }
    std::uint32_t enemy(const char* name) {
        for (const auto& e : g.entities_)
            if (e.alive && e.kind == 1 && e.name == name && g.actors_.find(e.handle) && g.actors_.find(e.handle)->alive)
                return e.handle;
        throw std::runtime_error(std::string(name) + " missing");
    }
    // An open place in sight of the enemy (the death_retry check's placement).
    void face(std::uint32_t bot) {
        const Vec3 at = g.actors_.find(bot)->position;
        const float floor = ground(at, 10, 300);
        const Bounds hull{{-14, -14, -40}, {14, 14, 40}};
        const float offset = player().position.z - ground(player().position, 0, 400);
        for (int i = 0; i != 16; ++i) {
            const float a = float(i) * 0.3926991f;
            const Vec3 q{at.x + std::cos(a) * 300, at.y + std::sin(a) * 300, floor + 200};
            const float h = ground(q, 0, 500);
            if (std::isnan(h) || std::fabs(h - floor) > 150) continue;
            if (g.collision_->trace({q.x, q.y, h + 45}, {q.x, q.y, h + 45.5f}, hull, 0x200).hit) continue;
            if (g.collision_->trace({q.x, q.y, h + 60}, {at.x, at.y, floor + 60}, Bounds{}, 0x200).hit) continue;
            g.actors_.set_position(g.player_, {q.x, q.y, h + (std::isnan(offset) ? 40.f : offset)});
            return;
        }
        throw std::runtime_error("no open place in sight of the enemy");
    }
    int state() { return player().combat_state; }
    void death() {
        face(enemy("bot_surlar_2_0"));
        event = "first hit and death";
        for (int i = 0; i < 60 * 60 && state() != 4 && state() != 5; ++i) step();
        require(state() == 4, "the enemy never killed the player");
        for (int i = 0; i < 20 * 60 && state() == 4; ++i) step();
        require(state() == 5, "the dying clip never ended");
        event = "death screen";
        idle(120);
        event = "Enter retry";
        const int before = preparations;
        GameInput enter;
        enter.retry = true;
        step(enter);
        for (int i = 0; i < 120 * 60 && (g.load_pending() || !g.controlled_player()); ++i) step();
        require(preparations > before && g.controlled_player(), "Enter did not reload a playable checkpoint");
        event = "play after the retry";
        idle(3 * 60);
    }
    void pickup() {
        event = "enemy killed";
        const auto bot = enemy("bot_surlar_2_0");
        g.actors_.hurt(bot, 1000, g.player_);
        const Game::Entity* dropped = nullptr;
        for (int i = 0; i < 20 * 60 && !dropped; ++i) {
            step();
            for (const auto& e : g.entities_) if (e.alive && e.pickup_kind == 1 && e.name == "dropped_weapon") dropped = &e;
        }
        require(dropped != nullptr, "the killed enemy dropped no weapon to pick up");
        event = "weapon pickup";
        const auto handle = dropped->handle;
        // A full slot refuses the pickup (or turns it into ammunition): empty it first, as a player would.
        const auto kind = WeaponKind(dropped->pickup_weapon[0]);
        const bool rifle = kind != WeaponKind::cz75 && kind != WeaponKind::magnum;
        const auto held = player().weapon_slots[rifle ? 1 : 0];
        if (held != WeaponKind::none) {
            require(player().selected_slot == (rifle ? 1 : 0), "the pickup's slot is not the selected one");
            GameInput drop;
            drop.drop_weapon = true;
            press(drop);
            idle(60);
            require(player().weapon_slots[rifle ? 1 : 0] == WeaponKind::none, "could not free the pickup's slot");
        }
        // Walk into it along its own x axis (the motion trace the player's movement runs).
        const auto& e = g.entities_[handle - 1];
        require(e.alive && e.model.has_bounds, "the dropped weapon has no pickup bounds");
        const auto hull = g.controlled_player()->hull;
        const auto half = (hull.maximum - hull.minimum) * .5f;
        const auto center = (e.model.bounds.minimum + e.model.bounds.maximum) * .5f;
        const auto from = transform_point(e.orientation, {e.model.bounds.minimum.x - std::hypot(half.x, half.y) - 1, center.y, center.z});
        const auto segment = transform_point(e.orientation, center) - from;
        g.trace_motion(from, original_normalized(segment), original_length(segment), hull, 0, 0x200, 7, true, g.player_, true);
        g.dispatch_actor_events();
        if (g.entities_[handle - 1].alive) {
            const auto& left = g.entities_[handle - 1];
            bool takeable = false;
            for (const auto& p : left.model.parts) takeable |= p.mesh && (p.trace_mask & 0x1000u);
            throw std::runtime_error("the dropped weapon was not picked up (kind " + std::to_string(int(kind)) +
                ", slots " + std::to_string(int(player().weapon_slots[0])) + "/" + std::to_string(int(player().weapon_slots[1])) +
                ", visible " + std::to_string(left.visible) + std::to_string(left.model.visible) + ", takeable " +
                std::to_string(takeable) + ", length " + std::to_string(original_length(segment)) + ")");
        }
        idle(3 * 60);
    }
    void explosion() {
        event = "barrel explosion";
        std::uint32_t barrel = 0;
        for (const auto& e : g.entities_)
            if (e.alive && e.kind == 0 && e.model.name == "obj_barrel_02" && e.explosion_damage > 0) { barrel = e.handle; break; }
        require(barrel != 0, "no explosive barrel in this level");
        g.damage_entity(barrel, 10, g.player_, ActorHit{});
        require(!g.entities_[barrel - 1].alive, "the barrel did not explode");
        idle(5 * 60);
    }
    void run() {
        g.set_loading_presenter(this, +[](void*, std::string_view, float) {}, nullptr, &FirstUseCheck::prepared);
        g.boot();
        enter("2");
        weapons();
        death();
        pickup();
        enter("4");
        explosion();
        if (late.empty() && late_sounds.empty() && late_meshes.empty()) return;
        for (const auto& [texture, where] : late) std::cerr << "first use in play: " << texture << " at " << where << '\n';
        for (const auto& [sound, where] : late_sounds) std::cerr << "first use in play: " << sound << " at " << where << '\n';
        for (const auto& [model, where] : late_meshes) std::cerr << "first use in play: " << model << " at " << where << '\n';
        throw std::runtime_error(std::to_string(late.size()) + " textures, " + std::to_string(late_sounds.size()) +
                                 " sounds and " + std::to_string(late_meshes.size()) + " models were not loaded with the level");
    }
};
}

int main(int argc, char** argv) {
    if (argc != 2) { std::cerr << "usage: check_first_use ROOT\n"; return 2; }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("pusu-first-use-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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
        pusu::FirstUseCheck check{game, ui, materials};
        check.run();
    } catch (const std::exception& error) {
        std::cerr << "first_use: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
