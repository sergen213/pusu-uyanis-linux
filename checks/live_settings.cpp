// In-game settings pages (docs/IN_GAME_SETTINGS.md), without a GPU:
// every launcher setting is reachable from the main and pause menus with mouse,
// keyboard and gamepad, changes go through the live path, the keep prompt
// reverts unconfirmed display changes, and settings.ini round-trips. A real
// SDL pointer in a window whose drawable is 1.4 times larger (desktop scale
// 1.4) hovers and clicks every tab, button, list and row label as drawn.
// Usage: check_live_settings ORIGINAL_ASSET_ROOT (skips with 77 without one).
#include "interface.hpp"
#include "live_settings.hpp"
#include "renderer_shared.hpp"
#include "renderer_vulkan.hpp"
#include "resources.hpp"
#include "settings.hpp"

#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <utility>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <atomic>
#include <thread>
#include <set>

namespace {
namespace fs = std::filesystem;
using pusu::Settings;

std::map<std::string, std::string> keys(const Settings& s, const fs::path& scratch) {
    const auto file = scratch / "keys.ini";
    pusu::write_settings(file, s);
    std::map<std::string, std::string> result;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        const auto equal = line.find('=');
        result[line.substr(0, equal)] = line.substr(equal + 1);
    }
    return result;
}
std::set<std::string> changed(const Settings& a, const Settings& b, const fs::path& scratch) {
    const auto x = keys(a, scratch), y = keys(b, scratch);
    std::set<std::string> result;
    for (const auto& [key, value] : x) if (y.at(key) != value) result.insert(key);
    return result;
}

SDL_Event key(SDL_Scancode code) {
    SDL_Event event{};
    event.type = SDL_KEYUP;
    event.key.keysym.scancode = code;
    return event;
}
struct Driver {
    pusu::Interface& ui;
    void press(SDL_Scancode code) { ui.input(key(code), {0, 0}, true); }
    void pad(SDL_GameControllerButton button) {
        SDL_Event event{};
        event.type = SDL_CONTROLLERBUTTONDOWN;
        event.cbutton.which = 7;
        event.cbutton.button = Uint8(button);
        ui.input(event, {0, 0}, true);
        event.type = SDL_CONTROLLERBUTTONUP;
        ui.input(event, {0, 0}, true);
    }
    void click(pusu::Vec2 at) {
        SDL_Event event{};
        event.type = SDL_MOUSEMOTION;
        ui.input(event, at, false);
        event.type = SDL_MOUSEBUTTONUP;
        event.button.button = SDL_BUTTON_LEFT;
        ui.input(event, at, false);
    }
    // The page's controls are private; the check links with -fno-access-control.
    const auto& controls() { return ui.pages_.at(ui.active_page_).controls; }
    std::string focused() { return ui.focus_ >= 0 ? controls()[std::size_t(ui.focus_)].name : std::string(); }
    const pusu::Interface::Control& control(std::string_view name) {
        for (const auto& c : controls()) if (c.name == name) return c;
        throw std::runtime_error("No control " + std::string(name) + " on " + ui.active_page_);
    }
    // Move the keyboard focus to a control by pressing Down.
    bool focus(std::string_view name) {
        for (int i = 0; i < 80; ++i) { press(SDL_SCANCODE_DOWN); if (focused() == name) return true; }
        return false;
    }
    // Pointer events as the game delivers them: SDL events in window units, mapped by
    // pusu::event_mouse like game_main does. The drawable is 1.4 times the window (desktop scale 1.4).
    int window_width = 2743, window_height = 1543, drawable_width = 3840, drawable_height = 2160;
    void screen(int drawable_w, int drawable_h) {
        drawable_width = drawable_w; drawable_height = drawable_h;
        window_width = int(std::lround(drawable_w / 1.4)); window_height = int(std::lround(drawable_h / 1.4));
        ui.set_drawable_size(unsigned(drawable_w), unsigned(drawable_h));
    }
    // Window position of a drawable pixel.
    std::pair<int, int> window_point(pusu::Vec2 pixel) const {
        return {int(std::lround(pixel.x * window_width / drawable_width)), int(std::lround(pixel.y * window_height / drawable_height))};
    }
    void pointer_at(Uint32 type, std::pair<int, int> at) {
        SDL_Event event{};
        event.type = type;
        if (type == SDL_MOUSEMOTION) { event.motion.x = at.first; event.motion.y = at.second; }
        else { event.button.button = SDL_BUTTON_LEFT; event.button.x = at.first; event.button.y = at.second; }
        const auto mouse = pusu::event_mouse(event, 0, 0, window_width, window_height, drawable_width, drawable_height);
        ui.input(event, mouse.point, mouse.outside, mouse.off_screen);
    }
    void pointer(Uint32 type, pusu::Vec2 pixel) { pointer_at(type, window_point(pixel)); }
    void sdl_click(pusu::Vec2 pixel) {
        pointer(SDL_MOUSEMOTION, pixel);
        pointer(SDL_MOUSEBUTTONDOWN, pixel);
        pointer(SDL_MOUSEBUTTONUP, pixel);
    }
    // Drawable pixel of an authored point of control c. Original UI: the centred 4:3 box. Enhanced
    // UI (docs/IN_GAME_SETTINGS.md, "Enhanced UI menu canvas"): the whole drawable at the box's
    // scale; left of the panel column (x < 330) keeps its distance to the left edge, the panel
    // column and right of it to the right edge, the background scenery stays centred.
    bool canvas = false;
    pusu::Vec2 pixel(const pusu::Interface::Control& c, pusu::Vec2 at) const {
        const auto box = pusu::interface_viewport(drawable_width, drawable_height);
        const float sx = box.width / 1024.f, sy = box.height / 768.f;
        float x = box.left + at.x * sx;
        if (canvas && c.shader != "menu_background" && c.shader != "menu_door_glow")
            x += c.rect.x < 330 ? -box.left : float(drawable_width - box.width - box.left);
        return {x, box.top + at.y * sy};
    }
    // Middle (or `across` of the width) of a control's drawn text, authored units: Interface::update
    // draws text at rect.x, centred on the rect.
    pusu::Vec2 drawn(const pusu::Interface::Control& c, float across = .5f) {
        const float height = ui.fonts_.at(c.font).height;
        const float y = c.rect.y + std::trunc((c.rect.height - height) * .5f + .5f) + height * .5f;
        const float width = c.list ? c.rect.width : ui.text_width(c.font, c.text);
        return {c.rect.x + width * across, y};
    }
    // Drawable-pixel rectangle of a drawn quad.
    pusu::RenderRect quad_pixels(const pusu::InterfaceQuad& q) const {
        if (q.full_viewport)
            return {q.rect.x * drawable_width / 1024, q.rect.y * drawable_height / 768,
                    q.rect.width * drawable_width / 1024, q.rect.height * drawable_height / 768};
        const auto box = pusu::interface_viewport(drawable_width, drawable_height);
        const float sx = box.width / 1024.f, sy = box.height / 768.f;
        return {box.left + q.rect.x * sx, box.top + q.rect.y * sy, q.rect.width * sx, q.rect.height * sy};
    }
    // A glyph of the menu font is drawn with its middle inside this drawable-pixel box.
    bool glyph_in(pusu::Vec2 low, pusu::Vec2 high) {
        ui.update(0, {});
        for (const auto& q : ui.draw_data()) {
            if (!q.font_atlas || q.color[3] <= 0) continue;
            const auto r = quad_pixels(q);
            const float x = r.x + r.width * .5f, y = r.y + r.height * .5f;
            if (x >= low.x - 1 && x <= high.x + 1 && y >= low.y - 1 && y <= high.y + 1) return true;
        }
        return false;
    }
    const pusu::InterfaceQuad* cursor() {
        ui.update(0, {});
        for (const auto& q : ui.draw_data()) if (q.shader == "mouse_icon") return &q;
        return nullptr;
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 77;
    const auto scratch = fs::temp_directory_path() / ("pusu-live-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(scratch);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); } } cleanup{scratch};
    SDL_setenv("XDG_DATA_HOME", scratch.c_str(), 1);
    SDL_setenv("XDG_CONFIG_HOME", scratch.c_str(), 1);
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) throw std::runtime_error(SDL_GetError());
    struct Quit { ~Quit() { SDL_Quit(); } } quit;

    // settings.ini round-trip: every field, written and read back unchanged.
    {
        Settings all;
        all.renderer = "vulkan"; all.enhanced_ui = true; all.width = 1366; all.height = 768;
        all.display_index = 1; all.refresh_hz = 75; all.fullscreen = true; all.vsync = false;
        all.gamepad = false; all.buffer_use = true; all.ragdolls = false; all.reference_fov = 97.25f;
        all.mouse_sensitivity = -12.5f; all.msaa = 0; all.anisotropy = 4; all.gamma = 1.3f; all.bloom = false;
        all.ray_tracing = true; all.render_scale = 77; all.ray_shadows = false; all.ray_reflections = false;
        all.ray_ao = true; all.ray_gi = true; all.ray_gi_second_bounce = true; all.ray_gi_filter = true;
        all.ray_contacts = true; all.ray_area_lights = true; all.ray_ao_filter = true; all.hdr_tonemapping = false;
        all.temporal_upscale = false; all.ray_caster_shadows = false; all.ray_dynamic_lights = false;
        all.lighting_bounce = 1.75f; all.fsr_upscale = true; all.fsr_frame_generation = true; all.fsr_quality = "balanced";
        all.exposure_ev = -1.5f; all.rt_quality = 4; all.rt_debug = 3; all.rt_samples = 9; all.rt_max_height = 900;
        all.rt_radius = 31.5f; all.sun_angle = 2.25f; all.sky_strength = 3.5f; all.rt_volume = true; all.auto_exposure = true;
        all.adaptation_speed = 2.5f; all.virtual_light_enabled = true; all.virtual_light_azimuth = 123.5f;
        all.virtual_light_elevation = -33.25f; all.virtual_light_red = .1f; all.virtual_light_green = .2f;
        all.virtual_light_blue = .3f; all.virtual_light_strength = 9.5f; all.water_quality = 0;
        all.restore_opening_dialogue = true; all.master_volume = .3f; all.sfx_volume = .4f; all.music_volume = .6f;
        assert(all != Settings{});
        pusu::write_settings(scratch / "round.ini", all);
        assert(pusu::read_settings(scratch / "round.ini") == all);
        // Each key alone, through the text form the live path uses.
        const auto defaults = keys(Settings{}, scratch);
        for (const auto& [name, value] : keys(all, scratch)) {
            Settings one = all;
            pusu::assign_setting(one, name, defaults.at(name));
            pusu::assign_setting(one, name, value);
            assert(one == all);
        }
    }

    pusu::AssetStore assets(argv[1]);
    pusu::MaterialLibrary materials(assets);
    const auto file = scratch / "settings.ini";
    Settings settings;
    settings.renderer = "vulkan"; settings.ray_tracing = true; settings.rt_quality = 2;
    settings.msaa = 0; settings.hdr_tonemapping = true; settings.virtual_light_enabled = true;
    settings.render_scale = 80; settings.enhanced_ui = false;
    settings.ray_ao = settings.ray_ao_filter = settings.ray_gi = true;
    pusu::write_settings(file, settings);
    pusu::Interface ui(assets, settings, materials);
    ui.set_settings_file(file);
    pusu::LiveSettings* owner = nullptr;
    std::vector<std::string> game_actions, actions;
    ui.set_action_handler([&](const pusu::MenuAction& action) {
        actions.push_back(action.name);
        if (!owner->action(action)) game_actions.push_back(action.name);
    });
    pusu::LiveSettings live(settings, ui, file, true);
    owner = &live;
    // Saving runs in the background: wait for it before reading the file back.
    const auto on_disk = [&] { live.flush(); return pusu::read_settings(file); };
    pusu::VulkanCapabilities caps;
    caps.available = caps.hardware_ray_tracing = caps.msaa = caps.anisotropy = caps.bloom = caps.gamma = caps.vsync = true;
    caps.ray_shadows = caps.ray_reflections = caps.ray_ao = caps.ray_gi = caps.ray_contacts = caps.ray_area_lights = true;
    caps.ray_ao_filter = caps.hdr_tonemapping = caps.temporal_upscale = caps.fsr_upscale = caps.fsr_frame_generation = true;
    caps.msaa_values = {0, 2, 4, 8};
    caps.anisotropy_values = {1, 2, 4, 8, 16};
    caps.present_modes = {"fifo", "immediate"};
    caps.renderer = "Check GPU";
    live.set_backend(caps);

    // Every launcher setting is changed by some row (the original GÖRÜNTÜ, SES and
    // KONTROLLER rows keep gamma, effect/music volume and mouse sensitivity).
    std::set<std::string> covered{"gamma", "sfx_volume", "music_volume", "mouse_sensitivity"};
    const auto base = settings;
    for (const auto& row : live.rows()) {
        const auto count = row.labels(base).size();
        for (std::size_t i = 0; i < count; ++i) {
            auto candidate = base;
            row.apply(candidate, int(i));
            try { for (const auto& name : changed(base, candidate, scratch)) covered.insert(name); }
            catch (const std::runtime_error&) {} // A combination the live path refuses.
        }
    }
    // FSR choices need FSR on; borderless and exclusive fullscreen need the mode rows.
    for (const auto& row : live.rows()) {
        auto start = base;
        start.fsr_upscale = true;
        start.fullscreen = true;
        start.lighting_bounce = 1.5f; // Lighting quality sets it, as the launcher presets did.
        for (std::size_t i = 0; i < row.labels(start).size(); ++i) {
            auto candidate = start;
            row.apply(candidate, int(i));
            try { for (const auto& name : changed(start, candidate, scratch)) covered.insert(name); }
            catch (const std::runtime_error&) {}
        }
    }
    std::set<std::string> launcher{"renderer", "enhanced_ui", "width", "height", "fullscreen", "vsync", "gamepad",
        "buffer_use", "ragdolls", "reference_fov", "mouse_sensitivity", "msaa", "anisotropy", "render_scale", "gamma",
        "bloom", "ray_tracing", "ray_shadows", "ray_reflections", "ray_ao", "ray_gi", "ray_gi_second_bounce",
        "ray_gi_filter", "ray_contacts", "ray_area_lights", "ray_ao_filter", "ray_caster_shadows", "ray_dynamic_lights",
        "lighting_bounce", "rt_quality", "rt_samples", "rt_volume", "fsr_quality", "fsr_upscale", "fsr_frame_generation",
        "temporal_upscale", "hdr_tonemapping", "exposure_ev", "virtual_light_enabled", "virtual_light_azimuth",
        "virtual_light_elevation", "virtual_light_red", "virtual_light_green", "virtual_light_blue",
        "virtual_light_strength", "restore_opening_dialogue", "water_quality", "master_volume", "sfx_volume", "music_volume"};
    // The dummy video driver has one display and no refresh rates.
    if (SDL_GetNumVideoDisplays() > 1) launcher.insert("display_index");
    for (const auto& name : launcher)
        if (!covered.contains(name)) { std::cerr << "No in-game row changes " << name << '\n'; return 1; }

    Driver drive{ui};
    // Main menu → AYARLAR → GELİŞMİŞ by keyboard; the pause menu is the same page in play.
    for (const bool playing : {false, true}) {
        ui.set_game_active(playing);
        ui.show_menu("ana_sayfa");
        assert(drive.focus("ayarlar"));
        drive.press(SDL_SCANCODE_RETURN);
        assert(ui.active_page() == "ayarlar_goruntu");
        assert(drive.focus("gelismis"));
        drive.press(SDL_SCANCODE_RETURN);
        assert(ui.active_page() == "gs_hazir");
        drive.press(SDL_SCANCODE_ESCAPE);
        assert(ui.active_page() == "ana_sayfa");
    }
    // Tabs: E/Page Down and the right shoulder forward, Q and the left shoulder back.
    ui.show_menu("gs_hazir");
    drive.press(SDL_SCANCODE_E);
    assert(ui.active_page() == "gs_ekran");
    drive.pad(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    assert(ui.active_page() == "gs_goruntu");
    drive.pad(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    drive.press(SDL_SCANCODE_Q);
    assert(ui.active_page() == "gs_hazir");
    drive.press(SDL_SCANCODE_Q);
    assert(ui.active_page() == "gs_oyun");

    // Every row: reachable, and Left/Right (keyboard, gamepad and mouse in turn)
    // changes the live settings, asks for a rebuild or opens the keep prompt.
    int method = 0;
    for (const auto& row : live.rows()) {
        auto start = base;
        // Rows that only apply with another choice made first.
        if (row.name == "fsr_kalite" || row.name == "fsr_kare") { start.fsr_upscale = true; start.render_scale = 100; }
        if (row.name == "zamansal") start.render_scale = 80;
        settings = start;
        live.set_backend(caps);
        ui.show_menu(row.page);
        const std::string list = "list_gs_" + row.name;
        if (!drive.focus(list)) { std::cerr << "Keyboard cannot reach " << list << '\n'; return 1; }
        if (!drive.control(list).enabled && row.name == "ekran" && SDL_GetNumVideoDisplays() == 1) continue;
        if (!drive.control(list).enabled) { std::cerr << list << " disabled: " << drive.control(list).help << '\n'; return 1; }
        const auto before = settings;
        const auto step = [&](int direction) {
            switch (method % 3) {
            case 0: drive.press(direction > 0 ? SDL_SCANCODE_RIGHT : SDL_SCANCODE_LEFT); break;
            case 1: drive.pad(direction > 0 ? SDL_CONTROLLER_BUTTON_DPAD_RIGHT : SDL_CONTROLLER_BUTTON_DPAD_LEFT); break;
            default: {
                const auto& c = drive.control(list);
                drive.click({c.rect.x + c.rect.width * (direction > 0 ? .9f : .1f), c.rect.y + c.rect.height * .5f});
            }
            }
        };
        bool rebuild = false, prompt = false;
        for (int direction : {1, -1}) {
            step(direction);
            rebuild = live.take_rebuild().has_value();
            prompt = live.prompt_open();
            if (settings != before || rebuild || prompt) break;
        }
        if (!(settings != before || rebuild || prompt)) { std::cerr << list << " changes nothing\n"; return 1; }
        if (prompt) {
            // Escape answers No: the display goes back and nothing was saved.
            assert(ui.active_page() == "gs_onay");
            assert(on_disk().width == before.width && on_disk().fullscreen == before.fullscreen);
            drive.press(SDL_SCANCODE_ESCAPE);
            assert(!live.prompt_open() && ui.active_page() == row.page);
            assert(settings == before);
        } else if (!rebuild) {
            // Saved at once, and the file reads back as the live settings.
            assert(on_disk() == settings);
        }
        ++method;
    }

    // Keep prompt: the countdown reverts; EVET keeps and saves.
    settings = base;
    live.set_backend(caps);
    assert(live.set("vsync", "0"));
    ui.show_menu("gs_ekran");
    assert(drive.focus("list_gs_kip"));
    drive.press(SDL_SCANCODE_RIGHT);
    assert(live.prompt_open() && settings.fullscreen);
    live.update(14.5f);
    assert(live.prompt_open());
    live.update(1);
    assert(!live.prompt_open() && !settings.fullscreen && !on_disk().fullscreen);
    ui.show_menu("gs_ekran");
    assert(drive.focus("list_gs_kip"));
    drive.press(SDL_SCANCODE_RIGHT);
    assert(drive.focus("gs_onay_evet"));
    drive.press(SDL_SCANCODE_RETURN);
    assert(!live.prompt_open() && settings.fullscreen && on_disk().fullscreen);
    // The original Ekran Boyutu row goes through the same prompt.
    settings = base;
    live.set_backend(caps);
    ui.show_menu("ayarlar_goruntu");
    assert(drive.focus("list_ekran_boyutu"));
    drive.press(SDL_SCANCODE_RIGHT);
    drive.press(SDL_SCANCODE_LEFT);
    if (live.prompt_open()) {
        drive.press(SDL_SCANCODE_ESCAPE);
        assert(settings.width == base.width && settings.height == base.height);
    }

    // The pointer: on every page, each control the keyboard can reach, and each row label, is under
    // the cursor where it is drawn, and a click there does what Enter does (opens the page, sends
    // the action, steps the list, starts a key binding). Original UI on a 16:9 drawable (the 4:3
    // box), then the Enhanced UI canvas on 16:9, 21:9, 16:10 and 4:3 drawables. The Enhanced UI pack
    // is not in the source tree; its menu panorama is what turns the canvas on.
    struct Layout { bool canvas; int width, height; };
    for (const auto layout : {Layout{false, 3840, 2160}, Layout{true, 3840, 2160}, Layout{true, 5040, 2160},
                              Layout{true, 3840, 2400}, Layout{true, 2880, 2160}}) {
        drive.canvas = layout.canvas;
        drive.screen(layout.width, layout.height);
        ui.menu_panorama_ = layout.canvas ? "textures/3te_panorama/menu_background.jpg" : "";
        const auto where = std::to_string(layout.width) + "x" + std::to_string(layout.height) + (layout.canvas ? " Enhanced" : " Original");
        // The cursor at the left and right window edges: drawn under the pointer on the canvas,
        // hidden beside the 4:3 box in the Original UI, as in the original game.
        ui.show_menu("ana_sayfa");
        for (const int x : {0, drive.window_width - 1}) {
            drive.pointer_at(SDL_MOUSEMOTION, {x, drive.window_height / 2});
            const auto* cursor = drive.cursor();
            const float pointer = float(x) * drive.drawable_width / drive.window_width;
            const auto box = pusu::interface_viewport(drive.drawable_width, drive.drawable_height);
            if (layout.canvas) {
                // mouse_icon's hotspot is 16 units right of its left side.
                if (!cursor || std::abs(drive.quad_pixels(*cursor).x + 16 * box.width / 1024.f - pointer) > 2) {
                    std::cerr << where << ": no cursor under the pointer at window x " << x << '\n';
                    return 1;
                }
            } else if (box.left > 0 && cursor) {
                std::cerr << where << ": cursor drawn beside the 4:3 box\n";
                return 1;
            }
        }
        std::vector<std::string> pages;
        for (const auto& [name, page] : ui.pages_) pages.push_back(name);
        int clicked = 0, tabs = 0;
        for (const auto& page : pages) {
            ui.show_menu(page);
            if (layout.canvas) {
                // Nothing leaves the screen but the ornament, which already left the 4:3 picture.
                drive.pointer_at(SDL_MOUSEMOTION, {drive.window_width / 2, drive.window_height - 1});
                ui.update(0, {});
                for (const auto& q : ui.draw_data()) {
                    if (q.shader == "menu_background_mukarnas" || q.shader == "mouse_icon" || q.color[3] <= 0) continue;
                    const auto r = drive.quad_pixels(q);
                    if (r.x < -.5f || r.y < -.5f || r.x + r.width > drive.drawable_width + .5f || r.y + r.height > drive.drawable_height + .5f) {
                        std::cerr << where << ": " << page << " draws " << q.shader << " off screen\n";
                        return 1;
                    }
                }
            }
            if (page == "emegi_gecenler") continue; // Scrolling credits; its buttons are on other pages too.
            const auto count = drive.controls().size();
            for (std::size_t i = 0; i < count; ++i) {
                settings = base;
                live.set_backend(caps);
                ui.show_menu(page);
                const auto c = drive.controls()[i];
                if (!c.enabled || c.z < 0 || c.font.empty()) continue;
                const bool reachable = !c.target.empty() || (c.list && !c.items.empty()) || c.name == "oyuna_devam" ||
                    c.name == "yeni_oyun" || c.name == "default" || c.name == "oyun_yukle_yukle" ||
                    c.name.ends_with("_evet") || c.name.starts_with("gs_");
                // Added rows' labels hover like the original Ekran Boyutu label (help line).
                const bool row_label = c.name.starts_with("item_gs_") && c.frame;
                if (!reachable && !row_label) continue;
                const auto at = drive.pixel(c, drive.drawn(c, c.list ? .9f : .5f));
                drive.pointer(SDL_MOUSEMOTION, at);
                if (drive.focused() != c.name) {
                    std::cerr << where << ": pointer over " << c.name << " on " << page << " hovers '" << drive.focused() << "'\n";
                    return 1;
                }
                // ... and the control's text is drawn there.
                const float line = ui.fonts_.at(c.font).height;
                const auto text = drive.drawn(c, 0);
                const auto low = drive.pixel(c, {text.x, text.y - line * .5f});
                const auto high = drive.pixel(c, {c.list ? c.rect.x + c.rect.width : text.x + ui.text_width(c.font, c.text), text.y + line * .5f});
                if (!drive.glyph_in(low, high)) {
                    std::cerr << where << ": " << c.name << " on " << page << " is not drawn where it is hit\n";
                    return 1;
                }
                if (!reachable) continue;
                actions.clear();
                const int selected = c.selected;
                drive.sdl_click(at);
                const auto delivered = [&](const std::string& name) { return std::find(actions.begin(), actions.end(), name) != actions.end(); };
                // Opening a page announces it, also when it is the page already shown.
                const bool opened = (!c.target.empty() && delivered(c.target + "_on_activate")) || ui.active_page() != page;
                const bool sent = delivered(c.name);
                const bool binding = ui.binding_ != nullptr;
                const bool stepped = c.list && ui.active_page() == page && drive.control(c.name).selected != selected;
                if (!(opened || sent || binding || stepped)) {
                    std::cerr << where << ": click on " << c.name << " on " << page << " did nothing\n";
                    return 1;
                }
                ++clicked;
                if (c.name.starts_with("gs_tab_")) ++tabs;
                ui.binding_ = nullptr;
                live.take_rebuild();
                if (live.prompt_open()) drive.press(SDL_SCANCODE_ESCAPE);
            }
        }
        // Five inactive tabs on each of the six GELİŞMİŞ pages, plus the active one sending its name.
        assert(tabs == 36);
        std::cout << where << ", window 1/1.4 of the drawable: " << clicked << " controls clicked where drawn\n";
    }
    // Subtitles: 10 units from the left of the 4:3 box in the Original UI, from the screen's left edge
    // (and as far from its bottom) on the Enhanced UI canvas.
    ui.hide_menu();
    ui.set_subtitle_text(0, "Altyaz\xfd");
    ui.set_subtitle_quad("subtitle", true);
    for (const bool canvas : {false, true}) {
        drive.screen(2560, 1080);
        ui.menu_panorama_ = canvas ? "textures/3te_panorama/menu_background.jpg" : "";
        ui.update(0, {});
        const pusu::InterfaceQuad* glyph = nullptr;
        for (const auto& q : ui.draw_data()) if (q.font_atlas) { glyph = &q; break; }
        assert(glyph);
        const auto box = pusu::interface_viewport(drive.drawable_width, drive.drawable_height);
        const float s = box.width / 1024.f, x = drive.quad_pixels(*glyph).x;
        const float left = canvas ? 10 * s : box.left + 10 * s;
        if (std::abs(x - left) > 1) {
            std::cerr << (canvas ? "Enhanced" : "Original") << " subtitle starts at x " << x << ", not " << left << '\n';
            return 1;
        }
    }
    ui.set_subtitle_quad({}, false);
    ui.menu_panorama_ = {};
    drive.canvas = false;

    // The renderer refuses what this device lacks, and fit_capabilities lowers it.
    settings = base;
    auto gl = caps;
    gl.hardware_ray_tracing = gl.fsr_upscale = gl.fsr_frame_generation = false;
    gl.msaa_values = {0, 4};
    gl.anisotropy_values = {1, 2, 4};
    gl.present_modes = {"fifo"};
    live.set_backend(gl);
    assert(!live.set("msaa", "8"));
    assert(settings.msaa == base.msaa);
    auto wanted = base;
    wanted.renderer = "opengl"; wanted.msaa = 8; wanted.anisotropy = 16; wanted.vsync = false;
    assert(pusu::fit_capabilities(wanted, gl));
    assert(wanted.msaa == 4 && wanted.anisotropy == 4 && wanted.vsync && wanted.ray_tracing);
    // Renderer and ray-tracing changes become rebuild requests, nothing else changes yet.
    live.set_backend(caps);
    assert(live.set("renderer", "opengl"));
    const auto request = live.take_rebuild();
    assert(request && request->renderer == "opengl" && settings.renderer == "vulkan");
    // Presets: Original asks for OpenGL, Ray-Traced for a ray-query device.
    assert(live.set("preset", "orijinal") && live.take_rebuild()->renderer == "opengl");
    settings.ray_tracing = false;
    assert(live.set("preset", "isin"));
    const auto traced = live.take_rebuild();
    assert(traced && traced->ray_tracing && traced->rt_quality == 2);
    // Menu actions the settings pages do not own still reach the game.
    ui.show_menu("ana_sayfa");
    assert(!game_actions.empty());
    // A slow disk never holds up a frame: every write takes 800 ms here.
    {
        using clock = std::chrono::steady_clock;
        const auto delay = std::chrono::milliseconds(800);
        const auto slow_file = scratch / "slow.ini";
        Settings slow_settings = base;
        pusu::write_settings(slow_file, slow_settings);
        pusu::Interface slow_ui(assets, slow_settings, materials);
        slow_ui.set_settings_file(slow_file);
        std::atomic<int> writes{0};
        double worst = 0;
        {
            pusu::LiveSettings slow(slow_settings, slow_ui, slow_file, true, [&](const fs::path& path, const Settings& value) {
                std::this_thread::sleep_for(delay);
                pusu::write_settings(path, value);
                ++writes;
            });
            slow_ui.set_action_handler([&](const pusu::MenuAction& action) { slow.action(action); });
            slow.set_backend(caps);
            Driver slow_drive{slow_ui};
            // 40 frames, each changing a setting: no frame waits for the disk.
            for (int frame = 0; frame < 40; ++frame) {
                const auto start = clock::now();
                assert(slow.set("reference_fov", std::to_string(60 + frame)));
                slow.update(1.0f / 60);
                worst = std::max(worst, std::chrono::duration<double, std::milli>(clock::now() - start).count());
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            assert(slow.save_pending());
            if (worst >= 50) { std::cerr << "a frame took " << worst << " ms while a settings save was pending\n"; return 1; }
            // Read-after-write: after a flush the file holds the newest settings, and the
            // 40 changes were coalesced into a few writes.
            slow.flush();
            assert(pusu::read_settings(slow_file) == slow_settings && slow_settings.reference_fov == 99);
            assert(slow.settings_writes() <= 3);
            // Revert wins: a display change waits for EVET; a change made meanwhile is
            // queued with the old display values, and HAYIR (here the countdown) keeps those.
            const auto before = slow_settings;
            assert(slow.set("bloom", before.bloom ? "0" : "1")); // A write is now in progress.
            slow_ui.show_menu("gs_ekran");
            assert(slow_drive.focus("list_gs_kip"));
            slow_drive.press(SDL_SCANCODE_RIGHT);
            assert(slow.prompt_open() && slow_settings.fullscreen != before.fullscreen);
            assert(slow.set("reference_fov", "70"));
            slow.update(16);
            assert(!slow.prompt_open() && slow_settings.fullscreen == before.fullscreen);
            slow.flush();
            const auto reverted = pusu::read_settings(slow_file);
            assert(reverted.fullscreen == before.fullscreen && reverted.width == before.width);
            assert(reverted.bloom != before.bloom && reverted.reference_fov == 70);
            // Quit with a write pending: the last change still reaches the file.
            assert(slow.set("reference_fov", "75"));
        }
        assert(pusu::read_settings(slow_file).reference_fov == 75);
        std::cout << "Slow settings saves (800 ms each): slowest frame " << worst << " ms, " << writes << " writes\n";
    }
    std::cout << "In-game settings: " << live.rows().size() << " rows reachable and live\n";
    return 0;
}
