#include "live_settings.hpp"

#include "interface.hpp"
#include "renderer_vulkan.hpp"
#include "update_client.hpp"

#include <SDL.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace pusu {
namespace {
// Tabs of GELİŞMİŞ, in tab-row order.
constexpr std::array<std::pair<std::string_view, std::string_view>, 6> tabs{{
    {"gs_hazir", "Hazır"}, {"gs_ekran", "Ekran"}, {"gs_goruntu", "Görüntü"},
    {"gs_isik", "Işık"}, {"gs_gunes", "Güneş"}, {"gs_oyun", "Oyun"}}};
constexpr std::string_view vulkan_only = "Yalnız Vulkan ile kullanılabilir.";
constexpr std::string_view needs_rays = "Önce ışın izlemeyi açın.";

std::string format(double value, const char* pattern) {
    char text[32];
    std::snprintf(text, sizeof text, pattern, value);
    return text;
}
bool contains(const std::vector<int>& values, int value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}
bool has_mode(const VulkanCapabilities& b, std::string_view mode) {
    return std::find(b.present_modes.begin(), b.present_modes.end(), mode) != b.present_modes.end();
}
bool vsync_off_possible(const VulkanCapabilities& b) {
    return has_mode(b, "immediate") || has_mode(b, "mailbox") || has_mode(b, "fifo_relaxed");
}

// One lighting tier (rt_quality 1-5), limited to what this backend supports
// (src/launcher_main.cpp apply_tier, kept identical).
void apply_tier(Settings& s, const VulkanCapabilities* b, int quality) {
    const bool fsr = s.fsr_upscale;
    apply_lighting_preset(s, lighting_tiers.at(static_cast<std::size_t>(quality)));
    // Without the target backend's capabilities, the rebuild fits them.
    if (!b) { if (fsr) s.temporal_upscale = false; return; }
    s.ray_shadows &= b->ray_shadows;
    s.ray_reflections &= b->ray_reflections;
    s.ray_ao &= b->ray_ao;
    s.ray_gi &= b->ray_gi;
    s.ray_contacts &= b->ray_contacts;
    s.ray_area_lights &= b->ray_area_lights;
    s.ray_ao_filter &= s.ray_ao && b->ray_ao_filter;
    s.ray_gi_filter &= s.ray_gi && s.ray_ao_filter;
    s.ray_gi_second_bounce &= s.ray_gi;
    s.bloom &= b->bloom;
    s.hdr_tonemapping &= b->hdr_tonemapping;
    if (fsr || !b->temporal_upscale) s.temporal_upscale = false;
    if (!fsr && !b->temporal_upscale) s.render_scale = 100;
}

int display_of(const Settings& s) {
    const int count = SDL_GetNumVideoDisplays();
    return s.display_index >= 0 && s.display_index < count ? s.display_index : 0;
}
struct Mode { int width, height, refresh; };
std::vector<Mode> display_modes(int display) {
    std::vector<Mode> result;
    for (int i = 0; i < SDL_GetNumDisplayModes(display); ++i) {
        SDL_DisplayMode m{};
        if (SDL_GetDisplayMode(display, i, &m) != 0 || m.w < 320 || m.h < 200 || m.w > 16384 || m.h > 16384) continue;
        result.push_back({m.w, m.h, m.refresh_rate});
    }
    return result;
}
std::string size_label(int w, int h) { return std::to_string(w) + "x" + std::to_string(h); }
std::vector<std::pair<int, int>> window_sizes(const Settings& s) {
    std::vector<std::pair<int, int>> sizes;
    for (const auto& m : display_modes(display_of(s)))
        if (std::find(sizes.begin(), sizes.end(), std::pair{m.width, m.height}) == sizes.end()) sizes.push_back({m.width, m.height});
    if (std::find(sizes.begin(), sizes.end(), std::pair{s.width, s.height}) == sizes.end()) sizes.push_back({s.width, s.height});
    return sizes;
}
std::vector<Mode> exclusive_modes(const Settings& s) {
    auto modes = display_modes(display_of(s));
    std::erase_if(modes, [](const Mode& m) { return m.refresh <= 0; });
    return modes;
}
int window_mode(const Settings& s) { return !s.fullscreen ? 0 : s.refresh_hz ? 2 : 1; }

// Page text in the original menu format. Strings are UTF-8 here and converted once.
struct PageText {
    std::string text;
    void raw(std::string_view line) { text += line; text += '\n'; }
    void add(std::string_view kind, std::string_view name) {
        text += "page_add_"; text += kind; text += ' '; text += name;
        text += "\npage_set_active_control "; text += name; text += '\n';
    }
    void set(std::string_view key, std::string_view value) {
        text += "    control_set_"; text += key; text += ' '; text += value; text += '\n';
    }
    static std::string quote(std::string_view value) { return "\"" + std::string(value) + "\""; }
    void colors(std::string_view normal, std::string_view over, std::string_view disabled) {
        set("color_normal", normal); set("color_over", over); set("color_disabled", disabled);
    }
    void background() {
        struct Art { const char* name; const char* xy; int w, h; const char* shader; };
        for (const auto& a : {Art{"frame_background", "0 0", 1024, 768, "menu_background"},
                              Art{"frame_mukarnas", "-320 70", 630, 630, "menu_background_mukarnas"},
                              Art{"frame_background_pusu", "0 120", 329, 213, "menu_background_pusu"},
                              Art{"frame_background_door_glow", "560 250", 287, 398, "menu_door_glow"}}) {
            add("button", a.name); set("xy", a.xy); set("width", std::to_string(a.w)); set("height", std::to_string(a.h));
            set("shader", quote(a.shader)); raw("    control_cant_scroll"); set("z", "-1");
        }
        add("button", "label_versiyon"); set("xy", "930 645"); set("font", quote("menu_secenekler"));
        set("text", quote("Sürüm 1.0")); colors("1.0 1.0 1.0 0.4", "1.0 1.0 1.0 0.4", "1.0 1.0 1.0 0.4");
    }
    void big(std::string_view name, float x, float y, std::string_view label, std::string_view target, bool active) {
        add("button", name); set("xy", format(x, "%g") + " " + format(y, "%g")); set("height", "40");
        set("font", quote("menu_ana_baslik_font")); set("text", quote(label)); set("width", "text_width");
        colors(active ? "0.0 0.0 0.0 1.0" : "0.42 0.42 0.42 1.0", "0.0 0.0 0.0 1.0", "0.42 0.42 0.42 0.5");
        if (!target.empty()) set("activate_page", quote(target));
    }
    void nav(bool update_page = false) {
        big("goruntu", 75, 335, "GÖRÜNTÜ", "ayarlar_goruntu", false);
        big("ses", 75, 385, "SES", "ayarlar_ses", false);
        big("kontroller", 75, 435, "KONTROLLER", "ayarlar_kontroller", false);
        big("gelismis", 75, 485, "GELİŞMİŞ", "gs_hazir", !update_page);
        big("surum", 75, 535, "YENİ SÜRÜM", "gs_surum", update_page);
        big("ana_menu", 75, 585, "ANA MENÜ", "ana_sayfa", false);
    }
    void panel() {
        add("button", "frame_goruntu"); set("xy", "330 183"); set("width", "619"); set("height", "436");
        set("shader", quote("menu_panel")); raw("    control_cant_scroll"); set("z", "-1");
    }
    void label(std::string_view name, float x, float y, std::string_view font, std::string_view value, std::string_view color) {
        add("button", name); set("xy", format(x, "%g") + " " + format(y, "%g")); set("font", quote(font));
        set("text", quote(value)); set("width", "text_width"); colors(color, color, color);
    }
    void section(std::string_view name, float y, std::string_view value) {
        label(name, 355, y, "menu_alt_baslik_font", value, "1.0 1.0 1.0 1.0");
    }
    // Tabs are clicked like the left-column items, so each has the height of its text line. Its top
    // is where a zero-height control centred on y 198 drew the text, so the tabs do not move.
    void tab_row(std::string_view active, float line_height) {
        float x = 355;
        const float top = 198 + std::trunc(.5f - line_height * .5f);
        constexpr std::array widths{58, 58, 82, 46, 64, 52};
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            const auto [page, title] = tabs[i];
            add("button", "gs_tab_" + std::string(page.substr(3)));
            set("xy", format(x, "%g") + " " + format(top, "%g")); set("height", format(line_height, "%g"));
            set("font", quote("menu_alt_baslik_font"));
            set("text", quote(title)); set("width", "text_width");
            const auto color = page == active ? "1.0 1.0 1.0 1.0" : "0.22 0.22 0.22 1.0";
            colors(color, "1.0 1.0 1.0 1.0", color);
            set("help_text", quote("Sekmeler arasında Q/E, Page Up/Down veya LB/RB ile geçebilirsiniz."));
            if (page != active) set("activate_page", quote(page));
            x += widths[i] + 22;
        }
    }
    void row(const LiveSettings::Row& r) {
        add("button", "item_gs_" + r.name); set("xy", "370 " + format(r.y, "%g")); set("height", "23");
        // The label is under the pointer like the original rows' labels (help line on hover).
        set("text", quote(r.label)); set("font", quote("menu_secenekler")); set("width", "text_width");
        set("frame", quote("menu_panel_small") + " 579 23 -20");
        colors("1.0 1.0 1.0 1.0", "1.0 1.0 1.0 1.0", "0.45 0.45 0.45 1.0"); set("help_text", quote(r.help));
        add("list", "list_gs_" + r.name); set("xy", "760 " + format(r.y, "%g")); set("width", "150"); set("height", "23");
        // Values in the labels' white: pale grey on the panel reads as disabled.
        set("font", quote("menu_secenekler")); colors("1.0 1.0 1.0 1.0", "1.0 1.0 1.0 1.0", "0.45 0.45 0.45 1.0");
        set("help_text", quote(r.help));
    }
    void action_row(std::string_view name, float y, std::string_view value, std::string_view help) {
        add("button", name); set("xy", "370 " + format(y, "%g")); set("height", "23"); set("width", "540");
        set("text", quote(value)); set("font", quote("menu_secenekler")); set("frame", quote("menu_panel_small") + " 579 23 -20");
        colors("1.0 1.0 1.0 1.0", "0.0 0.0 0.0 1.0", "0.45 0.45 0.45 1.0"); set("help_text", quote(help));
    }
};
} // namespace

std::string cp1254(std::string_view utf8) {
    static constexpr std::pair<std::string_view, char> letters[]{
        {"Ç", '\xC7'}, {"ç", '\xE7'}, {"Ğ", '\xD0'}, {"ğ", '\xF0'}, {"İ", '\xDD'}, {"ı", '\xFD'},
        {"Ö", '\xD6'}, {"ö", '\xF6'}, {"Ş", '\xDE'}, {"ş", '\xFE'}, {"Ü", '\xDC'}, {"ü", '\xFC'},
        {"â", '\xE2'}, {"Â", '\xC2'}, {"é", '\xE9'}};
    std::string out;
    out.reserve(utf8.size());
    for (std::size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) { out += static_cast<char>(c); ++i; continue; }
        bool found = false;
        for (const auto& [from, to] : letters)
            if (utf8.substr(i, from.size()) == from) { out += to; i += from.size(); found = true; break; }
        if (found) continue;
        out += '?';
        ++i;
        while (i < utf8.size() && (static_cast<unsigned char>(utf8[i]) & 0xC0) == 0x80) ++i;
    }
    return out;
}

bool fit_capabilities(Settings& s, const VulkanCapabilities& b) {
    const auto before = s;
    const auto down = [](const std::vector<int>& values, int value, int floor) {
        int best = floor;
        for (int v : values) if (v <= value) best = std::max(best, v);
        return best;
    };
    s.msaa = down(b.msaa_values, s.msaa, 0);
    s.anisotropy = down(b.anisotropy_values, s.anisotropy, 1);
    const bool vulkan = s.renderer == "vulkan";
    if (!s.vsync && !(vulkan ? vsync_off_possible(b) : has_mode(b, "immediate"))) s.vsync = true;
    if (s.vsync && !has_mode(b, "fifo")) s.vsync = false;
    if (!vulkan || !b.fsr_upscale) s.fsr_upscale = false;
    if (!s.fsr_upscale || !b.fsr_frame_generation) s.fsr_frame_generation = false;
    if (!vulkan) return s != before;
    if (s.fsr_upscale) { s.msaa = 0; s.temporal_upscale = false; }
    if (!b.hardware_ray_tracing) s.ray_tracing = false;
    if (s.render_scale < 100 && s.temporal_upscale && !b.temporal_upscale) s.temporal_upscale = false;
    if (s.ray_tracing && s.ray_ao && s.ray_ao_filter && !b.ray_ao_filter) s.ray_ao_filter = false;
    if (!b.bloom) s.bloom = false;
    if (!b.hdr_tonemapping) s.hdr_tonemapping = false;
    return s != before;
}

LiveSettings::LiveSettings(Settings& live, Interface& ui, std::filesystem::path file, bool ui_pack,
                           SettingsSaver::Write write)
    : live_(live), ui_(ui), file_(std::move(file)), ui_pack_(ui_pack), saved_(live),
      on_disk_(std::filesystem::exists(file_)), saver_(std::make_unique<SettingsSaver>(file_, std::move(write))) {
    build_rows();
    build_pages();
    ui_.set_settings_writer([this] { persist(); });
    // The original help still says a restart is needed; it no longer is.
    const auto help = cp1254("Ekran çözünürlüğünü değiştirebilirsiniz. Değişiklik hemen uygulanır.");
    ui_.set_help_text("item_ekran_boyutu", help);
    ui_.set_help_text("list_ekran_boyutu", help);
}

void LiveSettings::build_rows() {
    using S = Settings;
    const auto vk = [](const S& s) { return s.renderer == "vulkan"; };
    auto onoff = [](std::string page, std::string name, std::string label, float y, std::string help, bool S::* field,
                    std::function<std::string(const S&)> off, std::vector<std::string> names = {"Kapalı", "Açık"}) {
        Row r{std::move(page), std::move(name), std::move(label), std::move(help), y};
        r.labels = [names](const S&) { return names; };
        r.index = [field](const S& s) { return int(s.*field); };
        r.apply = [field](S& s, int i) { s.*field = i != 0; };
        r.off = std::move(off);
        return r;
    };
    // A list of numbers; the current value is added when it is not one of the steps.
    auto numbers = [](std::string page, std::string name, std::string label, float y, std::string help,
                      std::vector<double> steps, std::function<double(const S&)> get, std::function<void(S&, double)> put,
                      std::function<std::string(double)> show, std::function<std::string(const S&)> off) {
        auto values = [steps, get](const S& s) {
            auto v = steps;
            const double current = get(s);
            if (std::none_of(v.begin(), v.end(), [&](double x) { return std::abs(x - current) < 1e-5; })) {
                v.push_back(current);
                std::sort(v.begin(), v.end());
            }
            return v;
        };
        Row r{std::move(page), std::move(name), std::move(label), std::move(help), y};
        r.labels = [values, show](const S& s) { std::vector<std::string> l; for (double v : values(s)) l.push_back(show(v)); return l; };
        r.index = [values, get](const S& s) {
            const auto v = values(s);
            const double current = get(s);
            for (std::size_t i = 0; i < v.size(); ++i) if (std::abs(v[i] - current) < 1e-5) return int(i);
            return 0;
        };
        r.apply = [values, put](S& s, int i) { const auto v = values(s); put(s, v.at(std::size_t(i))); };
        r.off = std::move(off);
        return r;
    };
    auto range = [](double low, double high, double step) {
        std::vector<double> v;
        for (double x = low; x <= high + 1e-9; x += step) v.push_back(x);
        return v;
    };
    const auto none = [](const S&) { return std::string(); };
    const auto vulkan_off = [vk](const S& s) { return vk(s) ? std::string() : std::string(vulkan_only); };
    const auto rays_off = [this, vk](const S& s) -> std::string {
        if (!vk(s)) return std::string(vulkan_only);
        if (!s.ray_tracing) return std::string(needs_rays);
        return {};
    };

    // Ekran: window and upscaling.
    {
        Row r{"gs_ekran", "cizici", "Çizici", "OpenGL ya da Vulkan. Değiştirmek ekran kartını yeniden kurar; birkaç saniye siyah ekran görünür.", 253};
        r.labels = [](const S&) { return std::vector<std::string>{"OpenGL", "Vulkan"}; };
        r.index = [vk](const S& s) { return int(vk(s)); };
        r.apply = [](S& s, int i) {
            s.renderer = i ? "vulkan" : "opengl";
            // FSR needs Vulkan; keep the rest of the Vulkan preferences for later.
            if (!i) s.fsr_upscale = s.fsr_frame_generation = false;
        };
        r.off = none;
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_ekran", "ekran", "Ekran", "Oyunun gösterileceği ekran.", 278};
        r.labels = [](const S&) {
            std::vector<std::string> l{"Otomatik"};
            for (int i = 0; i < SDL_GetNumVideoDisplays(); ++i) {
                std::string name = SDL_GetDisplayName(i) ? SDL_GetDisplayName(i) : "";
                if (name.size() > 12) name.resize(12);
                l.push_back(std::to_string(i + 1) + ". " + name);
            }
            return l;
        };
        r.index = [](const S& s) { return std::clamp(s.display_index + 1, 0, SDL_GetNumVideoDisplays()); };
        r.apply = [](S& s, int i) { s.display_index = i - 1; if (s.refresh_hz) s.refresh_hz = 0; };
        r.off = [](const S&) { return SDL_GetNumVideoDisplays() > 1 ? std::string() : std::string("Yalnız bir ekran bağlı."); };
        r.display = true;
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_ekran", "kip", "Pencere kipi", "Pencere, kenarlıksız tam ekran (masaüstü çözünürlüğü) ya da seçilen çözünürlükte tam ekran.", 303};
        r.labels = [](const S&) { return std::vector<std::string>{"Pencere", "Kenarlıksız", "Tam ekran"}; };
        r.index = window_mode;
        r.apply = [](S& s, int i) {
            s.fullscreen = i != 0;
            s.refresh_hz = 0;
            if (i != 2) return;
            const auto modes = exclusive_modes(s);
            if (modes.empty()) return; // No exclusive modes: borderless.
            const Mode* best = &modes.front();
            for (const auto& m : modes)
                if (m.width == s.width && m.height == s.height && (best->width != s.width || best->height != s.height || m.refresh > best->refresh)) best = &m;
            s.width = best->width; s.height = best->height; s.refresh_hz = best->refresh;
        };
        r.off = none;
        r.display = true;
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_ekran", "cozunurluk", "Çözünürlük", "Pencere boyutu ya da tam ekran çözünürlüğü ve yenileme hızı.", 328};
        r.labels = [](const S& s) {
            std::vector<std::string> l;
            if (window_mode(s) == 0) for (auto [w, h] : window_sizes(s)) l.push_back(size_label(w, h));
            else if (window_mode(s) == 1) {
                SDL_DisplayMode m{};
                if (SDL_GetDesktopDisplayMode(display_of(s), &m) == 0) l.push_back(size_label(m.w, m.h));
                else l.push_back("-");
            } else {
                for (const auto& m : exclusive_modes(s)) l.push_back(size_label(m.width, m.height) + " " + std::to_string(m.refresh) + "Hz");
                if (l.empty() || std::none_of(exclusive_modes(s).begin(), exclusive_modes(s).end(), [&](const Mode& m) {
                        return m.width == s.width && m.height == s.height && m.refresh == s.refresh_hz; }))
                    l.push_back(size_label(s.width, s.height) + " " + std::to_string(s.refresh_hz) + "Hz");
            }
            return l;
        };
        r.index = [](const S& s) {
            if (window_mode(s) == 0) {
                const auto sizes = window_sizes(s);
                return int(std::find(sizes.begin(), sizes.end(), std::pair{s.width, s.height}) - sizes.begin());
            }
            if (window_mode(s) == 1) return 0;
            const auto modes = exclusive_modes(s);
            for (std::size_t i = 0; i < modes.size(); ++i)
                if (modes[i].width == s.width && modes[i].height == s.height && modes[i].refresh == s.refresh_hz) return int(i);
            return int(modes.size());
        };
        r.apply = [](S& s, int i) {
            if (window_mode(s) == 0) {
                const auto size = window_sizes(s).at(std::size_t(i));
                s.width = size.first; s.height = size.second;
            } else if (window_mode(s) == 2) {
                const auto modes = exclusive_modes(s);
                if (std::size_t(i) < modes.size()) { s.width = modes[i].width; s.height = modes[i].height; s.refresh_hz = modes[i].refresh; }
            }
        };
        r.off = [](const S& s) { return window_mode(s) == 1 ? std::string("Kenarlıksız tam ekran masaüstü çözünürlüğünü kullanır.") : std::string(); };
        r.display = true;
        rows_.push_back(std::move(r));
    }
    rows_.push_back(onoff("gs_ekran", "dikey", "Dikey eşitleme", 353, "Görüntüyü ekranın yenilenmesiyle eşitler; yırtılmayı önler.", &S::vsync,
        [this](const S& s) -> std::string {
            if (!backend_) return {};
            const bool off_possible = s.renderer == "vulkan" ? vsync_off_possible(*backend_) : has_mode(*backend_, "immediate");
            return off_possible && has_mode(*backend_, "fifo") ? std::string() : std::string("Bu ekran kartı yalnız bir seçeneğe izin veriyor.");
        }));
    {
        // Steady frame rate: an adaptive-sync display flickers when the rate swings across its floor.
        static constexpr std::array<int, 9> caps{0, 30, 40, 45, 60, 90, 120, 144, 160};
        Row r{"gs_ekran", "kare_siniri", "Kare sınırı",
              "Kare hızını sabit tutar; uyarlanır yenilemeli ekranda parlaklık titremesini önler.", 378};
        r.labels = [](const S&) { return std::vector<std::string>{"Kapalı", "30", "40", "45", "60", "90", "120", "144", "160"}; };
        r.index = [](const S& s) {
            if (!s.frame_rate_cap) return 0;
            int best = 1; // a value typed into settings.ini shows as the nearest choice
            for (int i = 1; i < int(caps.size()); ++i)
                if (std::abs(caps[std::size_t(i)] - s.frame_rate_cap) < std::abs(caps[std::size_t(best)] - s.frame_rate_cap)) best = i;
            return best;
        };
        r.apply = [](S& s, int i) { s.frame_rate_cap = caps.at(std::size_t(i)); };
        r.off = none;
        rows_.push_back(std::move(r));
    }
    rows_.push_back(numbers("gs_ekran", "aci", "Görüş açısı", 403, "4:3 ekrandaki yatay görüş açısı (derece). Geniş ekranda dikey açı korunur.",
        range(45, 130, 5), [](const S& s) { return double(s.reference_fov); }, [](S& s, double v) { s.reference_fov = float(v); },
        [](double v) { return format(v, "%g"); }, none));
    rows_.push_back(numbers("gs_ekran", "olcek", "Çizim ölçeği", 463, "3B sahne bu oranda çizilir; menü ve HUD tam çözünürlükte kalır.",
        range(50, 100, 5), [](const S& s) { return double(s.render_scale); }, [](S& s, double v) { s.render_scale = int(std::lround(v)); },
        [](double v) { return "%" + format(v, "%g"); },
        [vk](const S& s) -> std::string {
            if (!vk(s)) return std::string(vulkan_only);
            if (s.fsr_upscale && s.fsr_quality != "custom") return "FSR kalitesi Özel değilken ölçeği FSR belirler.";
            return {};
        }));
    rows_.push_back(onoff("gs_ekran", "zamansal", "Zamansal ölçekleme", 488, "Çizim ölçeği %100'ün altındayken önceki kareleri kullanarak keskinleştirir.", &S::temporal_upscale,
        [this, vk](const S& s) -> std::string {
            if (!vk(s)) return std::string(vulkan_only);
            if (s.fsr_upscale) return "FSR açıkken kullanılmaz.";
            if (s.render_scale >= 100 && !s.temporal_upscale) return "Çizim ölçeği %100 iken gerekmez.";
            if (backend_ && !backend_->temporal_upscale && !s.temporal_upscale) return "Bu ekran kartı desteklemiyor.";
            return {};
        }));
    {
        auto r = onoff("gs_ekran", "fsr", "FSR ölçekleme", 513, "AMD FSR ile daha düşük çözünürlükten keskin büyütme.", &S::fsr_upscale,
            [this, vk](const S& s) -> std::string {
                if (s.fsr_upscale) return {};
                if (!vk(s)) return std::string(vulkan_only);
                if (backend_ && !backend_->fsr_upscale) return "Bu ekran kartında ya da bu sürümde FSR yok.";
                if (s.msaa) return "Önce kenar yumuşatmayı kapatın.";
                if (s.temporal_upscale) return "Önce zamansal ölçeklemeyi kapatın.";
                return {};
            });
        r.apply = [](S& s, int i) { s.fsr_upscale = i != 0; if (!i) s.fsr_frame_generation = false; };
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_ekran", "fsr_kalite", "FSR kalitesi", "Özel, yukarıdaki çizim ölçeğini kullanır.", 538};
        r.labels = [](const S&) { return std::vector<std::string>{"Yerel (AA)", "Kalite", "Dengeli", "Performans", "Ultra perf.", "Özel"}; };
        r.index = [](const S& s) { return int(std::find(fsr_modes.begin(), fsr_modes.end(), std::string_view(s.fsr_quality)) - fsr_modes.begin()); };
        r.apply = [](S& s, int i) { s.fsr_quality = fsr_modes.at(std::size_t(i)); };
        r.off = [](const S& s) { return s.fsr_upscale ? std::string() : std::string("FSR ölçekleme kapalı."); };
        rows_.push_back(std::move(r));
    }
    rows_.push_back(onoff("gs_ekran", "fsr_kare", "FSR kare üretimi", 563, "Ara kareler üretir; oyun hızı değişmez.", &S::fsr_frame_generation,
        [this](const S& s) -> std::string {
            if (s.fsr_frame_generation) return {};
            if (!s.fsr_upscale) return "Önce FSR ölçeklemeyi açın.";
            if (backend_ && !backend_->fsr_frame_generation) return "Bu ekran kartında kullanılamıyor.";
            return {};
        }));

    // Görüntü: image quality and tone mapping.
    {
        Row r{"gs_goruntu", "msaa", "Kenar yumuşatma", "Çoklu örnekleme (MSAA). Yalnız ekran kartının desteklediği değerler.", 253};
        auto values = [this](const S& s) {
            auto v = backend_ ? backend_->msaa_values : std::vector<int>{0};
            if (!contains(v, s.msaa)) { v.push_back(s.msaa); std::sort(v.begin(), v.end()); }
            return v;
        };
        r.labels = [values](const S& s) { std::vector<std::string> l; for (int v : values(s)) l.push_back(v ? std::to_string(v) + "x" : "Kapalı"); return l; };
        r.index = [values](const S& s) { const auto v = values(s); return int(std::find(v.begin(), v.end(), s.msaa) - v.begin()); };
        r.apply = [values](S& s, int i) { s.msaa = values(s).at(std::size_t(i)); };
        r.off = [](const S& s) { return s.fsr_upscale ? std::string("FSR açıkken kenar yumuşatma kapalıdır.") : std::string(); };
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_goruntu", "anizotropi", "Doku süzme", "Eğik yüzeylerdeki dokuların netliği (anizotropik süzme).", 278};
        auto values = [this](const S& s) {
            auto v = backend_ ? backend_->anisotropy_values : std::vector<int>{1};
            if (!contains(v, s.anisotropy)) { v.push_back(s.anisotropy); std::sort(v.begin(), v.end()); }
            return v;
        };
        r.labels = [values](const S& s) { std::vector<std::string> l; for (int v : values(s)) l.push_back(std::to_string(v) + "x"); return l; };
        r.index = [values](const S& s) { const auto v = values(s); return int(std::find(v.begin(), v.end(), s.anisotropy) - v.begin()); };
        r.apply = [values](S& s, int i) { s.anisotropy = values(s).at(std::size_t(i)); };
        r.off = none;
        rows_.push_back(std::move(r));
    }
    rows_.push_back(onoff("gs_goruntu", "parilti", "Parıltı", 303, "Parlak ışıkların çevresinde hafif parıltı (bloom).", &S::bloom,
        [this](const S& s) { return backend_ && !backend_->bloom && !s.bloom ? std::string("Bu ekran kartında kullanılamıyor.") : std::string(); }));
    {
        Row r{"gs_goruntu", "su", "Su", "Gelişmiş: yansıyan, kırılan su; Orijinal: oyunun kendi su çizimi.", 328};
        r.labels = [](const S&) { return std::vector<std::string>{"Orijinal", "Gelişmiş"}; };
        r.index = [](const S& s) { return s.water_quality; };
        r.apply = [](S& s, int i) { s.water_quality = i; };
        r.off = vulkan_off;
        rows_.push_back(std::move(r));
    }
    rows_.push_back(onoff("gs_goruntu", "hdr", "HDR ton eşleme", 388, "Işığı geniş aralıkta hesaplayıp ekrana uygun tonlara çevirir. HDR10 ekran çıkışı değildir.", &S::hdr_tonemapping,
        [this, vk](const S& s) -> std::string {
            if (!vk(s)) return std::string(vulkan_only);
            if (backend_ && !backend_->hdr_tonemapping && !s.hdr_tonemapping) return "Bu ekran kartında kullanılamıyor.";
            return {};
        }));
    rows_.push_back(numbers("gs_goruntu", "pozlama", "Pozlama", 413, "HDR görüntünün parlaklığı (EV).",
        range(-4, 4, .5), [](const S& s) { return double(s.exposure_ev); }, [](S& s, double v) { s.exposure_ev = float(v); },
        [](double v) { return format(v, "%+g") + " EV"; },
        [vk](const S& s) -> std::string {
            if (!vk(s)) return std::string(vulkan_only);
            if (!s.hdr_tonemapping) return "HDR ton eşleme kapalıyken etkisizdir.";
            return {};
        }));

    // Işık: ray tracing.
    {
        auto r = onoff("gs_isik", "isin", "Işın izleme", 253, "Ekran kartının ışın izleme donanımını kullanır. Açıp kapatmak ekran kartını yeniden kurar.", &S::ray_tracing,
            [this, vk](const S& s) -> std::string {
                if (!vk(s)) return std::string(vulkan_only);
                if (backend_ && !backend_->hardware_ray_tracing && !s.ray_tracing) return "Bu ekran kartı ışın izlemeyi desteklemiyor.";
                return {};
            });
        // Switching on from the legacy value selects Balanced, as the launcher did.
        r.apply = [this](S& s, int i) {
            s.ray_tracing = i != 0;
            if (i && !s.rt_quality) apply_tier(s, nullptr, 2);
        };
        rows_.push_back(std::move(r));
    }
    {
        Row r{"gs_isik", "kalite", "Işık kalitesi", "Kapalı eski ışın etkilerini korur. Diğerleri sahneyi izlenen gölge ve sekme ışığıyla aydınlatır; daha yüksek kalite daha çok ekran kartı zamanı ister.", 278};
        r.labels = [](const S&) { return std::vector<std::string>{"Kapalı", "Performans", "Dengeli", "Kalite", "Ultra"}; };
        r.index = [](const S& s) { return std::min(s.rt_quality, 4); };
        r.apply = [this](S& s, int i) {
            if (!i) { s.rt_quality = 0; return; }
            if (std::min(s.rt_quality, 4) == i) return;
            apply_tier(s, backend_ && s.renderer == "vulkan" ? backend_ : nullptr, i);
        };
        r.off = rays_off;
        rows_.push_back(std::move(r));
    }
    struct Effect { const char* name; const char* label; float y; bool S::* field; const char* help; bool physical; };
    for (const auto& e : {
            Effect{"golge", "Işın gölgeleri", 303, &S::ray_shadows, "Işınla izlenen gölgeler. Orijinal pişmiş gölgeler korunur.", false},
            Effect{"karakter", "Karakter ve nesne gölgeleri", 328, &S::ray_caster_shadows, "Karakterler ve hareketli nesneler gölge düşürür.", true},
            Effect{"yansima", "Işın yansımaları", 353, &S::ray_reflections, "Uygun yüzeylerde ışınla izlenen yansımalar.", false},
            Effect{"ao", "Ortam örtmesi", 378, &S::ray_ao, "Köşe ve girintilerde ışınla izlenen gölgelenme.", false},
            Effect{"ao_suz", "Ortam örtmesi süzgeci", 403, &S::ray_ao_filter, "Ortam örtmesini önceki karelerle durultur.", false},
            Effect{"gi", "Dolaylı ışık", 428, &S::ray_gi, "Yakındaki yüzeylerden sekip gelen ışık.", false},
            Effect{"gi2", "İkinci sekme", 453, &S::ray_gi_second_bounce, "Dolaylı ışığa bir sekme daha ekler; daha pahalıdır.", false},
            Effect{"gi_suz", "Dolaylı ışık süzgeci", 478, &S::ray_gi_filter, "Dolaylı ışığı önceki karelerle durultur.", false},
            Effect{"temas", "Temas gölgeleri", 503, &S::ray_contacts, "Karakterlerin altında kısa gölgeler.", false},
            Effect{"alan", "Alan ışıkları", 528, &S::ray_area_lights, "Işık saçan pencere ve yüzeylerden gelen ışık.", false},
            Effect{"namlu", "Namlu ve patlama ışığı", 553, &S::ray_dynamic_lights, "Ateş ve patlamalar çevresini aydınlatır.", true}}) {
        const std::string name = e.name;
        const bool physical = e.physical;
        rows_.push_back(onoff("gs_isik", e.name, e.label, e.y, e.help, e.field,
            [this, rays_off, name, physical](const S& s) -> std::string {
                if (auto off = rays_off(s); !off.empty()) return off;
                if (physical && !s.rt_quality) return "Işık kalitesi Kapalı değilken kullanılabilir.";
                const auto* b = backend_;
                constexpr std::string_view unsupported = "Bu ekran kartında kullanılamıyor.";
                if (b && name == "ao" && !b->ray_ao && !s.ray_ao) return std::string(unsupported);
                if (b && name == "gi" && !b->ray_gi && !s.ray_gi) return std::string(unsupported);
                if (b && name == "temas" && !b->ray_contacts && !s.ray_contacts) return std::string(unsupported);
                if (b && name == "alan" && !b->ray_area_lights && !s.ray_area_lights) return std::string(unsupported);
                if (name == "ao_suz" && !s.ray_ao) return "Önce ortam örtmesini açın.";
                if (b && name == "ao_suz" && !b->ray_ao_filter && !s.ray_ao_filter) return std::string(unsupported);
                if (name == "gi2" && !s.ray_gi) return "Önce dolaylı ışığı açın.";
                if (name == "gi_suz" && !(s.ray_gi && s.ray_ao && s.ray_ao_filter)) return "Dolaylı ışık ve süzülmüş ortam örtmesi gerekir.";
                return {};
            }));
    }

    // Güneş: the optional added directional light.
    const auto sun_off = [vk](const S& s) -> std::string {
        if (!vk(s)) return std::string(vulkan_only);
        if (!s.virtual_light_enabled) return "Önce eklenen güneş ışığını açın.";
        return {};
    };
    rows_.push_back(onoff("gs_gunes", "gunes", "Eklenen güneş ışığı", 253, "Oyuna sonradan eklenen yönlü ışık; orijinal ışık ve gölgeler korunur.", &S::virtual_light_enabled, vulkan_off));
    rows_.push_back(numbers("gs_gunes", "yon", "Yön", 278, "Işığın geldiği yön, derece.", range(0, 345, 15),
        [](const S& s) { return double(s.virtual_light_azimuth); }, [](S& s, double v) { s.virtual_light_azimuth = float(v); },
        [](double v) { return format(v, "%g"); }, sun_off));
    rows_.push_back(numbers("gs_gunes", "yukseklik", "Yükseklik", 303, "Işığın ufuktan yüksekliği, derece.", range(-90, 90, 10),
        [](const S& s) { return double(s.virtual_light_elevation); }, [](S& s, double v) { s.virtual_light_elevation = float(v); },
        [](double v) { return format(v, "%g"); }, sun_off));
    struct Channel { const char* name; const char* label; float y; float S::* field; };
    for (const auto& c : {Channel{"kirmizi", "Kırmızı", 328, &S::virtual_light_red}, Channel{"yesil", "Yeşil", 353, &S::virtual_light_green},
                          Channel{"mavi", "Mavi", 378, &S::virtual_light_blue}}) {
        const auto field = c.field;
        rows_.push_back(numbers("gs_gunes", c.name, c.label, c.y, "Işığın rengi.", range(0, 1, .1),
            [field](const S& s) { return double(s.*field); }, [field](S& s, double v) { s.*field = float(v); },
            [](double v) { return "%" + format(std::round(v * 1000) / 10, "%g"); }, sun_off));
    }
    rows_.push_back(numbers("gs_gunes", "guc", "Güç", 403, "Işığın gücü.", {0, .05, .1, .25, .5, 1, 2, 4, 8, 16},
        [](const S& s) { return double(s.virtual_light_strength); }, [](S& s, double v) { s.virtual_light_strength = float(v); },
        [](double v) { return format(v, "%g"); }, sun_off));

    // Oyun.
    rows_.push_back(onoff("gs_oyun", "arayuz", "Arayüz", 253, "Orijinal ya da yüksek çözünürlüklü menü, yazı ve HUD.", &S::enhanced_ui,
        [this](const S& s) { return ui_pack_ || s.enhanced_ui ? std::string() : std::string("Gelişmiş arayüz paketi kurulu değil."); },
        {"Orijinal", "Gelişmiş"}));
    rows_.push_back(onoff("gs_oyun", "ceset", "Fizikli cesetler", 278, "Ölen düşmanlar fizikle yere düşer; kapalıyken orijinal donmuş poz kalır.", &S::ragdolls, none));
    rows_.push_back(onoff("gs_oyun", "kol", "Oyun kolu", 303, "Bağlı ilk oyun kolunu kullanır.", &S::gamepad, none));
    rows_.push_back(onoff("gs_oyun", "kullan", "Kısa 'Kullan' basışlarını tut", 328, "Hızlı 'Kullan' basışlarını kaçırmaz; eylem yine bırakınca olur.", &S::buffer_use, none));
    rows_.push_back(onoff("gs_oyun", "diyalog", "Eksik açılış diyaloğunu onar", 353, "Açılış sahnesindeki eksik Türkçe kaydı oyunun kendi dosyalarından çalar.", &S::restore_opening_dialogue, none));

    // SES: overall volume under the original Efekt and Müzik rows.
    {
        Row r{"ayarlar_ses", "genel", "Genel", "Bütün seslerin düzeyi.", 273};
        r.labels = [](const S&) { std::vector<std::string> l{"Kapalı"}; for (int i = 1; i <= 10; ++i) l.push_back(std::to_string(i * 10)); return l; };
        r.index = [](const S& s) { return std::clamp(int(std::lround(s.master_volume * 10)), 0, 10); };
        r.apply = [](S& s, int i) { s.master_volume = float(i) / 10; };
        r.off = none;
        rows_.push_back(std::move(r));
    }
}

void LiveSettings::build_pages() {
    for (const auto [page, title] : tabs) {
        PageText p;
        p.raw("page_new " + std::string(page));
        p.raw("page_set_back_page ana_sayfa");
        p.background();
        p.nav();
        p.panel();
        p.tab_row(page, ui_.font_height("menu_alt_baslik_font"));
        if (page == "gs_ekran") { p.section("label_gs_pencere", 233, "Pencere"); p.section("label_gs_olcekleme", 443, "Ölçekleme"); }
        if (page == "gs_goruntu") { p.section("label_gs_kalite", 233, "Görüntü kalitesi"); p.section("label_gs_ton", 368, "Ton eşleme"); }
        if (page == "gs_isik") p.section("label_gs_isin", 233, "Işın izleme");
        if (page == "gs_gunes") p.section("label_gs_gunes", 233, "Eklenen güneş ışığı");
        if (page == "gs_oyun") p.section("label_gs_oyun", 233, "Oyun");
        if (page == "gs_hazir") {
            p.section("label_gs_hazir", 233, "Hazır ayarlar");
            p.action_row("gs_hazir_orijinal", 253, "Orijinal", "OpenGL, oyunun ilk hâli: ek etki ve süzme yok.");
            p.action_row("gs_hazir_gelismis", 278, "Gelişmiş", "Vulkan; kenar yumuşatma, doku süzme, parıltı, gelişmiş su ve ton eşleme.");
            p.action_row("gs_hazir_isin", 303, "Işın izlemeli", "Gelişmiş ve Dengeli ışın izleme. Işın izleme donanımı gerekir.");
            p.label("label_gs_hazir_not", 370, 343, "menu_secenekler",
                    "Hazır ayar ekran, ses ve kontrol ayarlarına dokunmaz.", "0.7 0.7 0.7 1.0");
            p.label("label_gs_kart", 370, 368, "menu_secenekler", " ", "0.7 0.7 0.7 1.0");
        }
        for (const auto& row : rows_) if (row.page == page) p.row(row);
        p.label("label_gs_durum", 355, 590, "menu_secenekler", " ", "1.0 1.0 1.0 1.0");
        ui_.add_page_text(cp1254(p.text));
    }
    // GELİŞMİŞ in the left column of the original AYARLAR pages.
    for (const auto page : {"ayarlar_goruntu", "ayarlar_ses", "ayarlar_kontroller"}) {
        PageText p;
        p.raw("page_extend " + std::string(page));
        p.big("gelismis", 75, 485, "GELİŞMİŞ", "gs_hazir", false);
        p.big("surum", 75, 535, "YENİ SÜRÜM", "gs_surum", false);
        for (const auto& row : rows_) if (row.page == page) p.row(row);
        ui_.add_page_text(cp1254(p.text));
    }
    {
        PageText p;
        p.raw("page_extend ana_sayfa");
        // Under the menu picture (ÇIKIŞ ends at y 625, "Sürüm 1.0" at 650), on the dark margin;
        // the dark strip keeps it readable where the picture reaches further down. The 1024x768
        // layout scales as a whole, so this holds at every resolution.
        p.add("button", "frame_gs_not"); p.set("xy", "65 664"); p.set("width", "0"); p.set("height", "44");
        p.raw("    control_set_solid"); p.set("z", "-1");
        p.colors("0.0 0.0 0.0 0.6", "0.0 0.0 0.0 0.6", "0.0 0.0 0.0 0.6");
        p.label("label_gs_not", 75, 668, "menu_secenekler", " ", "1.0 1.0 1.0 1.0");
        p.set("height", "18");
        ui_.add_page_text(cp1254(p.text));
    }
    {
        // YENİ SÜRÜM: check, download and install from inside the game (§6).
        PageText p;
        p.raw("page_new gs_surum");
        p.raw("page_set_back_page ana_sayfa");
        p.background();
        p.nav(true);
        p.panel();
        p.section("label_gs_guncelleme", 203, "Güncelleme");
        p.label("label_gs_kurulu", 370, 233, "menu_secenekler", "Kurulu sürüm: " PUSU_VERSION, "1.0 1.0 1.0 1.0");
        p.label("label_gs_son", 370, 258, "menu_secenekler", "Son sürüm: denetlenmedi", "1.0 1.0 1.0 1.0");
        // Dark track, filled in the original's blood red.
        p.add("button", "frame_gs_cubuk"); p.set("xy", "370 298"); p.set("width", "540"); p.set("height", "18");
        p.raw("    control_set_solid"); p.set("z", "-1");
        p.colors("0.0 0.0 0.0 0.45", "0.0 0.0 0.0 0.45", "0.0 0.0 0.0 0.45");
        p.add("button", "frame_gs_dolu"); p.set("xy", "372 300"); p.set("width", "0"); p.set("height", "14");
        p.raw("    control_set_solid"); p.set("z", "-1");
        p.colors("0.62 0.04 0.04 1.0", "0.62 0.04 0.04 1.0", "0.62 0.04 0.04 1.0");
        p.label("label_gs_surum_durum", 370, 328, "menu_secenekler", " ", "1.0 1.0 1.0 1.0");
        p.label("label_gs_surum_durum2", 370, 353, "menu_secenekler", " ", "1.0 1.0 1.0 1.0");
        p.label("label_gs_surum_not", 370, 378, "menu_secenekler",
                "Kayıtlarınız, ayarlarınız ve oyun dosyalarınız korunur.", "1.0 1.0 1.0 1.0");
        // Enabled: black like the selected left-column item, red under the pointer. Disabled:
        // the grey of the unselected left-column items, so they stay readable.
        const auto action = [&](std::string_view name, float x, std::string_view text) {
            p.big(name, x, 540, text, {}, false);
            p.colors("0.0 0.0 0.0 1.0", "0.62 0.04 0.04 1.0", "0.42 0.42 0.42 1.0");
        };
        action("gs_surum_denetle", 380, "DENETLE");
        p.set("help_text", PageText::quote("GitHub'daki son kararlı sürümü denetler."));
        action("gs_surum_indir", 530, "İNDİR");
        p.set("help_text", PageText::quote("Yeni sürümü indirir ve doğrular; bu sırada oynamaya devam edebilirsiniz."));
        action("gs_surum_kur", 660, "KUR VE AÇ");
        p.set("help_text", PageText::quote("Yeni sürümü kurar ve oyunu yeni sürümle ana menüde yeniden açar."));
        ui_.add_page_text(cp1254(p.text));
    }
    {
        PageText p;
        p.raw("page_new gs_kur_onay");
        p.raw("page_set_back_page gs_surum");
        p.background();
        p.panel();
        p.label("item_gs_kur_onay", 470, 305, "menu_secenekler", "Oyun yeni sürümle yeniden başlayacak.", "1.0 1.0 1.0 1.0");
        p.label("label_gs_kur_kayip", 470, 330, "menu_secenekler",
                "Son kayıt noktasından sonraki ilerleme kaybolur.", "1.0 1.0 1.0 1.0");
        p.label("label_gs_kur_soru", 470, 355, "menu_secenekler", "Devam edilsin mi?", "1.0 1.0 1.0 1.0");
        p.big("gs_kur_evet", 555, 405, "EVET", {}, false);
        p.big("gs_kur_hayir", 655, 405, "HAYIR", "gs_surum", false);
        ui_.add_page_text(cp1254(p.text));
    }
    {
        // Keep-these-settings prompt, in the style of the original exit confirmation.
        PageText p;
        p.raw("page_new gs_onay");
        p.raw("page_set_back_page #gs_onay_hayir");
        p.background();
        p.panel();
        p.label("item_gs_onay", 470, 330, "menu_secenekler", "Bu ekran ayarları kalsın mı?", "1.0 1.0 1.0 1.0");
        p.label("label_gs_sayac", 470, 355, "menu_secenekler", "15 saniye içinde eski ayarlara dönülecek.", "1.0 1.0 1.0 1.0");
        p.big("gs_onay_evet", 555, 405, "EVET", {}, false);
        p.big("gs_onay_hayir", 655, 405, "HAYIR", {}, false);
        ui_.add_page_text(cp1254(p.text));
    }
}

void LiveSettings::set_backend(const VulkanCapabilities& backend) {
    backend_ = &backend;
    ui_.set_text("label_gs_kart", cp1254("Ekran kartı: " + backend.renderer.substr(0, 48)));
    refresh();
}

void LiveSettings::refresh() {
    for (const auto& row : rows_) {
        std::vector<std::string> labels;
        for (const auto& label : row.labels(live_)) labels.push_back(cp1254(label));
        const std::string list = "list_gs_" + row.name;
        ui_.set_list_items(row.page, list, labels);
        ui_.set_selected_item(row.page, list, std::clamp(row.index(live_), 0, std::max(0, int(labels.size()) - 1)));
        const auto off = row.off(live_);
        ui_.set_control_enabled(list, off.empty());
        ui_.set_control_enabled("item_gs_" + row.name, off.empty());
        ui_.set_help_text(list, cp1254(off.empty() ? row.help : off));
    }
    const int size = ui_.item_index("ayarlar_goruntu", "list_ekran_boyutu", size_label(live_.width, live_.height));
    if (size >= 0) ui_.set_selected_item("ayarlar_goruntu", "list_ekran_boyutu", size);
    ui_.set_text("label_gs_durum", cp1254(status_.empty() ? " " : status_));
}

void LiveSettings::status(std::string_view utf8) {
    status_ = utf8;
    ui_.set_text("label_gs_durum", cp1254(status_.empty() ? " " : status_));
}

void LiveSettings::notice(std::string_view utf8) {
    ui_.set_text("label_gs_not", cp1254(utf8));
    const bool two = utf8.find('\n') != std::string_view::npos;
    ui_.set_control_width("frame_gs_not", utf8.empty() ? 0.0f : 850.0f);
    ui_.set_control_rect_height("frame_gs_not", two ? 44.0f : 26.0f);
}

void LiveSettings::persist() {
    auto out = live_;
    if (prompt_) {
        // Unconfirmed display changes are never saved.
        out.display_index = prompt_->before.display_index; out.fullscreen = prompt_->before.fullscreen;
        out.refresh_hz = prompt_->before.refresh_hz; out.width = prompt_->before.width; out.height = prompt_->before.height;
    }
    if (out == saved_ && on_disk_) return;
    // Validate here so a refused value is reported at once; the disk write runs on
    // the saver's thread and never holds up a frame. Queueing replaces any older
    // queued settings, so after a "HAYIR" the reverted values are what ends up on disk.
    try { validate_settings(out); }
    catch (const std::exception& error) {
        std::cerr << "Settings not saved: " << error.what() << '\n';
        status("Ayarlar kaydedilemedi.");
        return;
    }
    saver_->save(out);
    saved_ = out;
    on_disk_ = true;
}

void LiveSettings::saver_errors() {
    if (const auto error = saver_->take_error()) {
        std::cerr << "Settings not saved: " << *error << '\n';
        status("Ayarlar kaydedilemedi.");
        on_disk_ = std::filesystem::exists(file_);
        saved_ = Settings{}; // Unknown what is on disk: the next change writes everything again.
    }
}

void LiveSettings::flush() {
    saver_->flush();
    saver_errors();
}

bool LiveSettings::commit(Settings c, bool ask) {
    if (c == live_) { refresh(); return true; }
    try { validate_settings(c); }
    catch (const std::exception& error) {
        std::cerr << "Setting refused: " << error.what() << '\n';
        status("Bu seçim diğer ayarlarla birlikte kullanılamaz.");
        refresh();
        return false;
    }
    if (c.renderer != live_.renderer || (c.renderer == "vulkan" && c.ray_tracing != live_.ray_tracing) ||
        c.enhanced_ui != live_.enhanced_ui) {
        rebuild_ = c;
        status("Ekran kartı yeniden kuruluyor...");
        refresh();
        return true;
    }
    if (backend_) {
        auto fitted = c;
        if (fit_capabilities(fitted, *backend_)) {
            status("Bu ayar bu ekran kartında kullanılamıyor.");
            refresh();
            return false;
        }
    }
    const bool display = c.display_index != live_.display_index || c.fullscreen != live_.fullscreen ||
        c.refresh_hz != live_.refresh_hz || c.width != live_.width || c.height != live_.height;
    const bool open = display && ask && !prompt_;
    if (open) prompt_ = Prompt{live_, std::string(ui_.active_page()), 15.0f};
    live_ = c;
    status({});
    persist();
    if (open) ui_.show_menu("gs_onay");
    refresh();
    return true;
}

void LiveSettings::close_prompt(bool keep) {
    if (!prompt_) return;
    const auto prompt = std::move(*prompt_);
    prompt_.reset();
    if (!keep) {
        live_.display_index = prompt.before.display_index; live_.fullscreen = prompt.before.fullscreen;
        live_.refresh_hz = prompt.before.refresh_hz; live_.width = prompt.before.width; live_.height = prompt.before.height;
    }
    status(keep ? "" : "Önceki ekran ayarlarına dönüldü.");
    persist();
    ui_.show_menu(prompt.page.empty() ? "gs_ekran" : prompt.page);
    refresh();
}

void LiveSettings::set_updates(UpdateClient& updates) {
    updates_ = &updates;
    refresh_update();
}

void LiveSettings::refresh_update() {
    if (!updates_) return;
    const auto view = updates_->view();
    using Stage = UpdateClient::Stage;
    std::string latest = "Son sürüm: denetlenmedi";
    if (!view.latest.empty()) {
        std::string_view tag = view.latest;
        if (tag.starts_with('v')) tag.remove_prefix(1);
        if (tag.ends_with("-linux")) tag.remove_suffix(6);
        latest = "Son sürüm: " + std::string(tag) + " (GitHub)";
    }
    ui_.set_text("label_gs_son", cp1254(latest));
    // The panel holds about 70 characters per line: a longer message continues on the next
    // line, broken after its last sentence or clause that fits.
    std::string first = view.message.empty() ? " " : view.message, second = " ";
    if (first.size() > 76) {
        for (std::string_view mark : {". ", "; ", ": ", ", "}) {
            const auto at = first.rfind(mark, 76);
            if (at != std::string::npos && at > 20) { second = first.substr(at + 2); first.resize(at + 1); break; }
        }
    }
    ui_.set_text("label_gs_surum_durum", cp1254(first));
    ui_.set_text("label_gs_surum_durum2", cp1254(second));
    ui_.set_control_width("frame_gs_dolu", float(std::lround(536 * std::clamp(view.fraction, 0.0, 1.0))));
    const bool busy = view.stage == Stage::checking || view.stage == Stage::downloading;
    ui_.set_control_enabled("gs_surum_denetle", updates_->installed() && !busy);
    ui_.set_control_enabled("gs_surum_indir", view.stage == Stage::checked && view.newer);
    ui_.set_control_enabled("gs_surum_kur", view.stage == Stage::ready);
}

void LiveSettings::update(float seconds) {
    saver_errors();
    if (updates_ && (ui_.active_page() == "gs_surum" || updates_->busy())) refresh_update();
    if (!prompt_) return;
    prompt_->left -= seconds;
    const int shown = std::max(0, int(std::ceil(prompt_->left)));
    if (shown != prompt_->shown) {
        prompt_->shown = shown;
        ui_.set_text("label_gs_sayac", cp1254(std::to_string(shown) + " saniye içinde eski ayarlara dönülecek."));
    }
    if (prompt_->left <= 0) close_prompt(false);
}

void LiveSettings::preset(Settings& s, std::string_view name) const {
    if (name != "orijinal" && name != "gelismis" && name != "isin") throw std::invalid_argument("Unknown preset");
    const bool enhanced = name != "orijinal";
    s.renderer = enhanced ? "vulkan" : "opengl";
    // Capabilities are known only for the backend in use; a rebuild fits the other one.
    const VulkanCapabilities* b = backend_ && live_.renderer == s.renderer ? backend_ : nullptr;
    s.msaa = 0;
    if (enhanced) {
        if (b) { for (int samples : b->msaa_values) if (samples <= 4) s.msaa = samples; }
        else s.msaa = 4;
    }
    s.anisotropy = enhanced ? (b && !b->anisotropy_values.empty() ? b->anisotropy_values.back() : 16) : 1;
    s.render_scale = 100;
    s.temporal_upscale = false;
    s.fsr_upscale = s.fsr_frame_generation = false;
    s.gamma = 1;
    s.bloom = enhanced && (!b || b->bloom);
    s.water_quality = enhanced ? 1 : 0;
    s.hdr_tonemapping = enhanced && (!b || b->hdr_tonemapping);
    s.exposure_ev = 0;
    s.virtual_light_enabled = false;
    s.ragdolls = enhanced;
    s.ray_tracing = s.ray_shadows = s.ray_reflections = false;
    s.ray_ao = s.ray_ao_filter = s.ray_contacts = false;
    s.ray_gi = s.ray_gi_second_bounce = s.ray_gi_filter = false;
    s.ray_area_lights = false;
    s.rt_quality = 0;
    if (!enhanced) s.ray_caster_shadows = s.ray_dynamic_lights = false;
    if (name == "isin") { s.ray_tracing = true; apply_tier(s, b, 2); }
}

bool LiveSettings::action(const MenuAction& action) {
    const std::string_view name = action.name;
    if (name.ends_with("_on_activate")) {
        if (name.starts_with("gs_") || name.starts_with("ayarlar_")) refresh();
        if (name == "gs_surum_on_activate") refresh_update();
        return false;
    }
    if (name == "gs_sekme") {
        const auto page = ui_.active_page();
        for (std::size_t i = 0; i < tabs.size(); ++i)
            if (tabs[i].first == page) {
                ui_.show_menu(tabs[(i + tabs.size() + std::size_t(action.index)) % tabs.size()].first);
                return true;
            }
        return true;
    }
    if (name == "gs_onay_evet" || name == "gs_onay_hayir") { close_prompt(name == "gs_onay_evet"); return true; }
    if (updates_ && name == "gs_surum_denetle") { updates_->check(); refresh_update(); return true; }
    if (updates_ && name == "gs_surum_indir") { updates_->download(); refresh_update(); return true; }
    if (updates_ && name == "gs_surum_kur") {
        if (updates_->view().stage != UpdateClient::Stage::ready) return true;
        // Never leave a level without asking: progress since the last checkpoint is lost.
        if (ui_.game_active()) ui_.show_menu("gs_kur_onay");
        else install_ = true;
        return true;
    }
    if (name == "gs_kur_evet") { install_ = true; return true; }
    if (name.starts_with("list_gs_")) {
        const auto row = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return "list_gs_" + r.name == name; });
        if (row == rows_.end()) return true;
        auto candidate = live_;
        row->apply(candidate, action.index);
        commit(std::move(candidate), true);
        return true;
    }
    if (name == "list_ekran_boyutu") {
        const auto split = action.value.find('x');
        auto candidate = live_;
        int w{}, h{};
        std::from_chars(action.value.data(), action.value.data() + split, w);
        std::from_chars(action.value.data() + split + 1, action.value.data() + action.value.size(), h);
        candidate.width = w; candidate.height = h; candidate.refresh_hz = 0;
        commit(std::move(candidate), true);
        return true;
    }
    if (name.starts_with("gs_hazir_")) {
        auto candidate = live_;
        preset(candidate, name.substr(9));
        commit(std::move(candidate), true);
        return true;
    }
    return false;
}

std::optional<Settings> LiveSettings::take_rebuild() { return std::exchange(rebuild_, std::nullopt); }

void LiveSettings::rebuild_finished(const Settings& applied, bool adjusted) {
    live_ = applied;
    status(adjusted ? "Bazı ayarlar bu ekran kartında kullanılamadığı için değiştirildi." : "");
    persist();
    refresh();
}

void LiveSettings::rebuild_failed(std::string_view reason) {
    std::cerr << "Renderer rebuild failed: " << reason << '\n';
    status("Ekran kartı bu ayarla açılamadı; önceki ayar korunuyor.");
    refresh();
}

void LiveSettings::rejected(std::string_view reason) {
    std::cerr << "Renderer refused live settings: " << reason << '\n';
    status("Ayar uygulanamadı; önceki ayar geri yüklendi.");
    persist();
    refresh();
}

bool LiveSettings::set(std::string_view key, std::string_view value, std::string* error) {
    auto candidate = live_;
    try {
        if (key == "preset") preset(candidate, value);
        else assign_setting(candidate, key, value);
    } catch (const std::exception& failure) {
        if (error) *error = failure.what();
        return false;
    }
    status({});
    const bool ok = commit(std::move(candidate), false);
    if (!ok && error) *error = status_;
    return ok;
}
} // namespace pusu
