#include "display_catalog.hpp"
#include "importer.hpp"
#include "launcher_art.hpp"
#include "settings.hpp"
#include "updater.hpp"

#include <gtk/gtk.h>
#include <json-c/json.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
struct Backend {
    std::string name, error, hardware;
    bool available{}, ray{}, msaa{}, anisotropy{}, bloom{}, gamma{}, vsync{};
    bool ray_shadows{}, ray_reflections{}, ray_ao{}, ray_gi{}, ray_contacts{}, ray_area_lights{}, ray_ao_filter{}, hdr_tonemapping{}, temporal_upscale{};
    bool fsr_upscale{}, fsr_frame_generation{};
    int max_msaa{}, max_anisotropy{1};
    std::vector<int> msaa_values, anisotropy_values;
    std::set<std::string> present_modes;
};

std::string query(const fs::path& executable, const char* option) {
    std::string binary = executable.string();
    gchar* arguments[] = {binary.data(), const_cast<gchar*>(option), nullptr};
    gchar *output = nullptr, *diagnostic = nullptr;
    gint status = 0;
    GError* error = nullptr;
    if (!g_spawn_sync(nullptr, arguments, nullptr, G_SPAWN_DEFAULT, nullptr, nullptr,
                      &output, &diagnostic, &status, &error)) {
        std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error("Cannot query native pusu-game: " + message);
    }
    std::unique_ptr<gchar, decltype(&g_free)> owned_output(output, g_free), owned_diagnostic(diagnostic, g_free);
    if (!g_spawn_check_wait_status(status, &error)) {
        std::string message = error->message;
        g_error_free(error);
        if (diagnostic && *diagnostic) message += "\n" + std::string(diagnostic);
        throw std::runtime_error(std::string("pusu-game ") + option + " failed: " + message);
    }
    if (!output || !*output) throw std::runtime_error(std::string("pusu-game ") + option + " returned no information.");
    return output;
}

json_object* member(json_object* object, const char* name, json_type type) {
    json_object* value = nullptr;
    if (!object || !json_object_object_get_ex(object, name, &value) || !json_object_is_type(value, type))
        throw std::runtime_error(std::string("Invalid native renderer capabilities field: ") + name);
    return value;
}

std::string text_value(json_object* value) {
    std::string result(json_object_get_string(value), json_object_get_string_len(value));
    if (result.find('\0') != std::string::npos)
        throw std::runtime_error("NUL byte in native renderer capabilities.");
    return result;
}

std::vector<Backend> discover(const fs::path& executable) {
    std::set<std::string> names;
    std::istringstream list(query(executable, "--list-renderers"));
    std::string name;
    while (std::getline(list, name)) {
        if (!name.empty() && name.back() == '\r') name.pop_back();
        if (name.empty()) continue;
        if (name != "opengl" && name != "vulkan") throw std::runtime_error("Native game reported an unknown settings backend: " + name);
        if (!names.insert(name).second) throw std::runtime_error("Native game reported a duplicate renderer: " + name);
    }
    if (names.empty()) throw std::runtime_error("The native game reports no implemented renderers.");
    const auto text = query(executable, "--capabilities");
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("Native renderer capability JSON is too large.");
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> tokener(json_tokener_new(), json_tokener_free);
    json_tokener_set_flags(tokener.get(), JSON_TOKENER_STRICT);
    std::unique_ptr<json_object, decltype(&json_object_put)> document(
        json_tokener_parse_ex(tokener.get(), text.c_str(), static_cast<int>(text.size())), json_object_put);
    if (json_tokener_get_error(tokener.get()) != json_tokener_success || !document)
        throw std::runtime_error("The native game returned malformed renderer capability JSON.");
    const auto consumed = json_tokener_get_parse_end(tokener.get());
    if (text.find_first_not_of(" \r\n\t", consumed) != std::string::npos)
        throw std::runtime_error("Unexpected text after native renderer capability JSON.");
    auto* entries = member(document.get(), "renderers", json_type_array);
    std::vector<Backend> result;
    std::set<std::string> seen;
    for (std::size_t i = 0; i < json_object_array_length(entries); ++i) {
        auto* entry = json_object_array_get_idx(entries, i);
        Backend backend;
        backend.name = text_value(member(entry, "name", json_type_string));
        if (!names.contains(backend.name) || !seen.insert(backend.name).second)
            throw std::runtime_error("Renderer capabilities disagree with --list-renderers.");
        backend.available = json_object_get_boolean(member(entry, "available", json_type_boolean));
        auto* features = member(entry, "features", json_type_object);
        auto boolean = [&](const char* field) { return json_object_get_boolean(member(features, field, json_type_boolean)) != 0; };
        backend.ray = boolean("hardware_ray_tracing");
        backend.msaa = boolean("msaa");
        backend.anisotropy = boolean("anisotropy");
        backend.bloom = boolean("bloom");
        backend.gamma = boolean("gamma");
        backend.vsync = boolean("vsync");
        backend.ray_shadows = boolean("ray_shadows");
        backend.ray_reflections = boolean("ray_reflections");
        backend.ray_ao = boolean("ray_ao");
        backend.ray_gi = boolean("ray_gi");
        backend.ray_contacts = boolean("ray_contacts");
        backend.ray_area_lights = boolean("ray_area_lights");
        backend.ray_ao_filter = boolean("ray_ao_filter");
        backend.fsr_upscale = boolean("fsr_upscale");
        backend.fsr_frame_generation = boolean("fsr_frame_generation");
        backend.temporal_upscale = boolean("temporal_upscale");
        backend.hdr_tonemapping = boolean("hdr_tonemapping");
        auto* hardware = member(entry, "hardware", json_type_object);
        const auto max_msaa = json_object_get_int64(member(hardware, "max_msaa", json_type_int));
        const auto max_anisotropy = json_object_get_int64(member(hardware, "max_anisotropy", json_type_int));
        if (max_msaa < 0 || max_msaa > std::numeric_limits<int>::max() ||
            max_anisotropy < 1 || max_anisotropy > std::numeric_limits<int>::max())
            throw std::runtime_error("Invalid native hardware sampling limits.");
        backend.max_msaa = static_cast<int>(max_msaa);
        backend.max_anisotropy = static_cast<int>(max_anisotropy);
        auto values = [&](const char* field, bool msaa, int maximum) {
            std::vector<int> result;
            auto* array = member(hardware, field, json_type_array);
            for (std::size_t n = 0; n < json_object_array_length(array); ++n) {
                auto* item = json_object_array_get_idx(array, n);
                if (!json_object_is_type(item, json_type_int))
                    throw std::runtime_error(std::string("Invalid native sampling array: ") + field);
                const auto value = json_object_get_int64(item);
                if (!(value == (msaa ? 0 : 1) || value == 2 || value == 4 || value == 8 || value == 16) ||
                    value > maximum || std::find(result.begin(), result.end(), value) != result.end())
                    throw std::runtime_error(std::string("Invalid native sampling value: ") + field);
                result.push_back(static_cast<int>(value));
            }
            std::sort(result.begin(), result.end());
            if (backend.available && (result.empty() || result.front() != (msaa ? 0 : 1)))
                throw std::runtime_error(std::string("Missing native sampling baseline: ") + field);
            return result;
        };
        backend.msaa_values = values("msaa_values", true, backend.max_msaa);
        backend.anisotropy_values = values("anisotropy_values", false, backend.max_anisotropy);
        auto* modes = member(hardware, "present_modes", json_type_array);
        for (std::size_t n = 0; n < json_object_array_length(modes); ++n) {
            auto* item = json_object_array_get_idx(modes, n);
            if (!json_object_is_type(item, json_type_string))
                throw std::runtime_error("Invalid native presentation mode type.");
            const std::string mode = text_value(item);
            if ((mode != "fifo" && mode != "immediate" && mode != "mailbox" && mode != "fifo_relaxed") ||
                !backend.present_modes.insert(mode).second)
                throw std::runtime_error("Invalid or duplicate native presentation mode.");
        }
        backend.hardware = text_value(member(hardware, "vendor", json_type_string)) + " — " +
            text_value(member(hardware, "renderer", json_type_string)) + " (" +
            text_value(member(hardware, "version", json_type_string)) + ")";
        if (backend.available) {
            if (backend.present_modes.empty() ||
                backend.vsync != backend.present_modes.contains("fifo") ||
                backend.msaa != (backend.msaa_values.size() > 1) ||
                backend.anisotropy != (backend.anisotropy_values.size() > 1) ||
                ((backend.ray_shadows || backend.ray_reflections || backend.ray_ao || backend.ray_gi || backend.ray_contacts || backend.ray_area_lights || backend.ray_ao_filter) && !backend.ray) ||
                (backend.fsr_frame_generation && !backend.fsr_upscale) ||
                (backend.name == "opengl" && (backend.fsr_upscale || backend.ray || backend.ray_shadows || backend.ray_reflections || backend.temporal_upscale || backend.hdr_tonemapping)))
                throw std::runtime_error("Inconsistent native renderer feature capabilities.");
        } else {
            backend.error = text_value(member(entry, "error", json_type_string));
            if (backend.fsr_upscale || backend.fsr_frame_generation ||
                backend.error.empty() || backend.ray || backend.msaa || backend.anisotropy || backend.bloom ||
                backend.gamma || backend.vsync || backend.ray_shadows || backend.ray_reflections || backend.ray_ao || backend.ray_gi || backend.ray_contacts || backend.ray_area_lights || backend.ray_ao_filter || backend.temporal_upscale || backend.hdr_tonemapping ||
                !backend.msaa_values.empty() || !backend.anisotropy_values.empty() || !backend.present_modes.empty())
                throw std::runtime_error("Unavailable native renderer must report an error and no supported features.");
        }
        result.push_back(std::move(backend));
    }
    if (seen != names) throw std::runtime_error("Renderer capabilities omit an implemented backend.");
    return result;
}

struct Launcher {
    fs::path data, settings_path, executable;
    pusu::Settings settings;
    std::vector<Backend> backends;
    bool querying{true};
    bool update_busy{};
    std::optional<pusu::Release> release;
    std::mutex update_mutex;
    double update_fraction{};
    std::string update_message;
    GtkWidget *window{}, *status{}, *game_ui{}, *renderer{}, *width{}, *height{}, *display{}, *mode{}, *vsync{}, *gamepad{}, *buffer_use{};
    GtkWidget *ragdolls{};
    std::vector<pusu::DisplayInfo> displays;
    std::vector<pusu::DisplayMode> exclusive;
    GtkWidget *fsr_upscale{}, *fsr_quality{}, *fsr_frame_generation{};
    GtkWidget *fov{}, *sensitivity{}, *msaa{}, *anisotropy{}, *gamma{}, *bloom{}, *ray{}, *render_scale{}, *temporal_upscale{};
    GtkWidget *ray_shadows{}, *ray_reflections{}, *ray_ao{}, *ray_gi{}, *ray_gi_second_bounce{}, *ray_gi_filter{}, *ray_contacts{}, *ray_area_lights{}, *ray_ao_filter{}, *hdr{}, *exposure{}, *light{};
    GtkWidget *azimuth{}, *elevation{}, *red{}, *green{}, *blue{}, *strength{};
    GtkWidget *lighting{}, *ray_caster_shadows{}, *ray_dynamic_lights{};
    // Lighting fields without a control of their own. Presets and Lighting quality set them.
    int rt_quality{}, rt_samples{};
    bool rt_volume{};
    float lighting_bounce{};
    GtkWidget *water{};
    GtkWidget *master{}, *sfx{}, *music{}, *restore_dialogue{}, *save{}, *play{};
    GtkWidget *check_update{}, *install_update{}, *update_status{}, *update_progress{};
    GtkWidget *original{}, *enhanced{}, *traced{}, *restore{};
    int pending_msaa{}, pending_anisotropy{};
    std::string sampled_backend;
    bool updating{};
    // Presentation: game artwork, the pages and their navigation, and the section rows are appended to.
    pusu::LauncherArt art;
    // Pages are siblings in one box with only the current one visible (GtkStack would hide the other
    // pages' controls from accessibility tools and the preset replay).
    GtkWidget *pages_box{}, *nav_box{}, *page{}, *page_box{}, *section{};
    std::size_t current_page{};
    std::vector<GtkWidget*> pages, settings_pages, nav;
    struct Mnemonic { guint keyval; GtkWidget *target, *page; };
    std::vector<Mnemonic> mnemonics;
};

// Every settings page is disabled while discovery or an update runs; navigation and Updates stay usable.
void set_settings_sensitive(Launcher& ui, bool sensitive) {
    for (auto* page : ui.settings_pages) gtk_widget_set_sensitive(page, sensitive);
}

void show_error(Launcher& ui, const std::string& message) {
    auto* dialog = gtk_message_dialog_new(GTK_WINDOW(ui.window), GTK_DIALOG_MODAL,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", message.c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

// One setting row in the current section: bold label left, control right, both explaining the setting.
void attach(Launcher& ui, const char* text, GtkWidget* control, const char* help) {
    auto* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "row");
    auto* label = gtk_label_new_with_mnemonic(text);
    gtk_style_context_add_class(gtk_widget_get_style_context(label), "row-label");
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), control);
    gtk_widget_set_tooltip_text(control, help);
    gtk_widget_set_tooltip_text(label, help);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    if (GTK_IS_CHECK_BUTTON(control)) gtk_widget_set_halign(control, GTK_ALIGN_END);
    else gtk_widget_set_size_request(control, 280, -1);
    gtk_box_pack_start(GTK_BOX(row), label, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(row), control, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ui.section), row, FALSE, FALSE, 0);
    const guint key = gtk_label_get_mnemonic_keyval(GTK_LABEL(label));
    if (key != GDK_KEY_VoidSymbol) ui.mnemonics.push_back({gdk_keyval_to_lower(key), control, ui.page});
}

GtkWidget* number(Launcher& ui, const char* label, double minimum, double maximum,
                  double step, guint digits, double initial, const char* help) {
    auto* spin = gtk_spin_button_new_with_range(minimum, maximum, step);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), digits);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), initial);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(spin), TRUE);
    attach(ui, label, spin, help);
    // Show the shortest text that still reads back as exactly the same value ("112", "0.25", not
    // "112.000000"), so focusing the field never changes what is saved.
    g_signal_connect(spin, "output", G_CALLBACK(+[](GtkSpinButton* control, gpointer) -> gboolean {
        const double value = gtk_adjustment_get_value(gtk_spin_button_get_adjustment(control));
        const int digits = static_cast<int>(gtk_spin_button_get_digits(control));
        char text[G_ASCII_DTOSTR_BUF_SIZE];
        for (int precision = 0; precision <= digits; ++precision) {
            std::snprintf(text, sizeof text, "%.*f", precision, value == 0 ? 0.0 : value);
            if (std::fabs(g_strtod(text, nullptr) - value) <= 1e-10) break;
        }
        if (std::strcmp(text, gtk_entry_get_text(GTK_ENTRY(control))) != 0) gtk_entry_set_text(GTK_ENTRY(control), text);
        return TRUE;
    }), nullptr);
    // Do not round untouched saved floats through the shorter displayed text.
    g_signal_connect(spin, "changed", G_CALLBACK(+[](GtkEditable* control, gpointer) {
        g_object_set_data(G_OBJECT(control), "edited", GINT_TO_POINTER(1));
    }), nullptr);
    return spin;
}

GtkWidget* toggle(Launcher& ui, const char* label, bool initial, const char* help) {
    auto* control = gtk_check_button_new();
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(control), initial);
    attach(ui, label, control, help);
    return control;
}

GtkWidget* combo(Launcher& ui, const char* label, const char* help) {
    auto* control = gtk_combo_box_text_new();
    attach(ui, label, control, help);
    return control;
}

const Backend* selected(const Launcher& ui) {
    const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(ui.renderer));
    if (!id) return nullptr;
    for (const auto& backend : ui.backends) if (backend.name == id) return &backend;
    return nullptr;
}

void samples(GtkWidget* combo, const std::vector<int>& values, int initial) {
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(combo));
    for (int value : values) {
        const auto id = std::to_string(value);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), id.c_str(), value == 0 ? "Off" : id.c_str());
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), std::to_string(initial).c_str());
}

pusu::Settings collect(Launcher& ui, bool commit_text = true) {
    const auto* backend = selected(ui);
    if (!backend) throw std::runtime_error("Saved renderer '" + ui.settings.renderer + "' is not implemented. Select an implemented renderer explicitly.");
    if (!backend->available) throw std::runtime_error(backend->name + " is unavailable: " + backend->error);
    pusu::Settings settings = ui.settings;
    settings.renderer = backend->name;
    // A build without the artwork must not erase the preference for one that has it.
    if (gtk_widget_get_sensitive(ui.game_ui))
        settings.enhanced_ui = gtk_combo_box_get_active(GTK_COMBO_BOX(ui.game_ui)) == 1;
    auto value = [&](GtkWidget* widget) {
        if (commit_text && gtk_widget_get_sensitive(widget) && g_object_get_data(G_OBJECT(widget), "edited")) {
            gtk_spin_button_update(GTK_SPIN_BUTTON(widget));
            g_object_set_data(G_OBJECT(widget), "edited", nullptr);
        }
        return gtk_spin_button_get_value(GTK_SPIN_BUTTON(widget));
    };
    auto checked = [](GtkWidget* widget) { return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)) != 0; };
    auto sample = [](GtkWidget* widget, const std::vector<int>& values, const char* name) {
        const char* id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget));
        if (!id) throw std::runtime_error(std::string("Saved ") + name + " is unsupported. Select an exact hardware-supported value.");
        const auto result = std::stoi(id);
        if (std::find(values.begin(), values.end(), result) == values.end())
            throw std::runtime_error(std::string("Unsupported ") + name + " selection.");
        return result;
    };
    settings.width = static_cast<int>(value(ui.width));
    settings.height = static_cast<int>(value(ui.height));
    settings.display_index = gtk_combo_box_get_active(GTK_COMBO_BOX(ui.display)) - 1;
    if (settings.display_index < -1) throw std::runtime_error("Saved display unavailable. Select a display.");
    const int mode = gtk_combo_box_get_active(GTK_COMBO_BOX(ui.mode));
    if (mode < 0) throw std::runtime_error("Saved mode unavailable. Select a window mode.");
    settings.fullscreen = mode != 0;
    settings.refresh_hz = mode >= 2 ? ui.exclusive.at(mode - 2).refresh_hz : 0;
    settings.gamepad = checked(ui.gamepad);
    settings.buffer_use = checked(ui.buffer_use);
    settings.ragdolls = checked(ui.ragdolls);
    settings.vsync = checked(ui.vsync);
    settings.reference_fov = static_cast<float>(value(ui.fov));
    settings.mouse_sensitivity = static_cast<float>(value(ui.sensitivity));
    settings.master_volume = static_cast<float>(value(ui.master));
    settings.sfx_volume = static_cast<float>(value(ui.sfx));
    settings.restore_opening_dialogue = checked(ui.restore_dialogue);
    settings.music_volume = static_cast<float>(value(ui.music));
    settings.msaa = sample(ui.msaa, backend->msaa_values, "MSAA");
    settings.temporal_upscale = checked(ui.temporal_upscale);
    settings.fsr_upscale = checked(ui.fsr_upscale);
    const auto* quality = gtk_combo_box_get_active_id(GTK_COMBO_BOX(ui.fsr_quality));
    if (!quality) throw std::runtime_error("Select an FSR quality mode.");
    settings.fsr_quality = quality;
    settings.fsr_frame_generation = checked(ui.fsr_frame_generation);
    pusu::validate_fsr(settings);
    if (settings.fsr_upscale && !backend->fsr_upscale)
        throw std::runtime_error("FSR upscaling is unavailable on this Vulkan configuration. Disable FSR.");
    if (settings.fsr_frame_generation && !backend->fsr_frame_generation)
        throw std::runtime_error("FSR frame generation is unavailable. Disable frame generation.");
    settings.render_scale = static_cast<int>(value(ui.render_scale));
    settings.anisotropy = sample(ui.anisotropy, backend->anisotropy_values, "anisotropy");
    settings.gamma = static_cast<float>(value(ui.gamma));
    settings.bloom = checked(ui.bloom);
    // Disabled OpenGL controls retain their displayed Vulkan preferences unchanged.
    settings.water_quality = checked(ui.water) ? 1 : 0;
    settings.ray_tracing = checked(ui.ray);
    settings.ray_shadows = checked(ui.ray_shadows);
    settings.ray_reflections = checked(ui.ray_reflections);
    settings.ray_ao = checked(ui.ray_ao);
    settings.ray_gi = checked(ui.ray_gi);
    settings.ray_gi_second_bounce = checked(ui.ray_gi_second_bounce);
    settings.ray_gi_filter = checked(ui.ray_gi_filter);
    settings.ray_contacts = checked(ui.ray_contacts);
    settings.ray_area_lights = checked(ui.ray_area_lights);
    settings.ray_ao_filter = checked(ui.ray_ao_filter);
    settings.ray_caster_shadows = checked(ui.ray_caster_shadows);
    settings.ray_dynamic_lights = checked(ui.ray_dynamic_lights);
    settings.rt_quality = ui.rt_quality;
    settings.rt_samples = ui.rt_samples;
    settings.rt_volume = ui.rt_volume;
    settings.lighting_bounce = ui.lighting_bounce;
    settings.hdr_tonemapping = checked(ui.hdr);
    settings.exposure_ev = static_cast<float>(value(ui.exposure));
    settings.virtual_light_enabled = checked(ui.light);
    settings.virtual_light_azimuth = static_cast<float>(value(ui.azimuth));
    settings.virtual_light_elevation = static_cast<float>(value(ui.elevation));
    settings.virtual_light_red = static_cast<float>(value(ui.red));
    settings.virtual_light_green = static_cast<float>(value(ui.green));
    settings.virtual_light_blue = static_cast<float>(value(ui.blue));
    settings.virtual_light_strength = static_cast<float>(value(ui.strength));
    if (settings.vsync ? !backend->present_modes.contains("fifo") :
        !(backend->present_modes.contains("immediate") || backend->present_modes.contains("mailbox") || backend->present_modes.contains("fifo_relaxed")))
        throw std::runtime_error(settings.vsync ? "VSync On is unsupported. Explicitly turn it off." : "VSync Off is unsupported. Explicitly turn it on.");
    if (settings.bloom && !backend->bloom)
        throw std::runtime_error("Bloom is unsupported. Explicitly disable it before saving or playing.");
    if (settings.gamma != 1.0f && !backend->gamma)
        throw std::runtime_error("Gamma correction is unsupported. Explicitly select gamma 1.");
    if (backend->name == "vulkan") {
        if (settings.ray_tracing && !backend->ray)
            throw std::runtime_error("Hardware ray tracing is unsupported. Explicitly disable the Vulkan master preference.");
        if (settings.ray_tracing && settings.ray_shadows && settings.virtual_light_enabled && !backend->ray_shadows)
            throw std::runtime_error("Hardware ray shadows are unsupported. Explicitly disable ray shadows or the enhanced directional light.");
        if (settings.ray_tracing && settings.ray_reflections && !backend->ray_reflections)
            throw std::runtime_error("Hardware ray reflections are unsupported. Explicitly disable ray reflections.");
        if (settings.ray_tracing && settings.ray_ao && !backend->ray_ao)
            throw std::runtime_error("Ray-traced ambient occlusion is unsupported. Disable ambient occlusion.");
        if (settings.ray_tracing && settings.ray_gi && !backend->ray_gi)
            throw std::runtime_error("Ray-traced diffuse lighting is unsupported. Disable indirect diffuse lighting.");
        if (settings.ray_tracing && settings.ray_contacts && !backend->ray_contacts)
            throw std::runtime_error("Ray-traced contact shadows are unsupported. Disable contact shadows.");
        if (settings.ray_tracing && settings.ray_ao && settings.ray_ao_filter && !backend->ray_ao_filter)
            throw std::runtime_error("Ray-traced AO filtering is unsupported. Disable AO filtering.");
        if (settings.ray_tracing && settings.ray_area_lights && !backend->ray_area_lights)
            throw std::runtime_error("Ray-traced area lights are unsupported. Disable area lights.");
        if (settings.render_scale < 100 && settings.temporal_upscale && !backend->temporal_upscale)
            throw std::runtime_error("Temporal upscaling requires a sampled float receiver. Disable temporal upscaling.");
        if (settings.hdr_tonemapping && !backend->hdr_tonemapping)
            throw std::runtime_error("HDR tone mapping is unsupported. Explicitly disable it.");
    }
    return settings;
}

void update_backend(Launcher& ui) {
    if (ui.updating || ui.update_busy) return;
    ui.updating = true;
    const Backend* backend = selected(ui);
    const bool available = backend && backend->available;
    const bool vulkan = available && backend->name == "vulkan";
    const bool ray = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray));
    const bool hdr = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.hdr));
    const bool light = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.light));
    // Keep unsupported saved values unselected, never replace them with a baseline.
    const std::string name = backend ? backend->name : "";
    if (ui.sampled_backend != name) {
        ui.sampled_backend = name;
        samples(ui.msaa, available ? backend->msaa_values : std::vector<int>{}, ui.pending_msaa);
        samples(ui.anisotropy, available ? backend->anisotropy_values : std::vector<int>{}, ui.pending_anisotropy);
    }
    for (auto* widget : {ui.msaa, ui.anisotropy, ui.gamma, ui.bloom, ui.vsync})
        gtk_widget_set_sensitive(widget, available);
    for (auto* widget : {ui.ray, ui.hdr, ui.light, ui.water}) gtk_widget_set_sensitive(widget, vulkan);
    gtk_widget_set_sensitive(ui.lighting, vulkan && ray);
    // Only the physical pipeline (any quality but Off) has these two effects.
    for (auto* widget : {ui.ray_caster_shadows, ui.ray_dynamic_lights})
        gtk_widget_set_sensitive(widget, vulkan && ray && ui.rt_quality);
    gtk_widget_set_sensitive(ui.ray_shadows, vulkan && ray);
    gtk_widget_set_sensitive(ui.ray_reflections, vulkan && ray);
    gtk_widget_set_sensitive(ui.ray_ao, vulkan && ray &&
        (backend->ray_ao || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_ao))));
    gtk_widget_set_sensitive(ui.ray_gi, vulkan && ray &&
        (backend->ray_gi || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_gi))));
    gtk_widget_set_sensitive(ui.ray_contacts, vulkan && ray &&
        (backend->ray_contacts || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_contacts))));
    gtk_widget_set_sensitive(ui.ray_area_lights, vulkan && ray &&
        (backend->ray_area_lights || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_area_lights))));
    gtk_widget_set_sensitive(ui.ray_gi_second_bounce, vulkan && ray && backend->ray_gi &&
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_gi)));
    gtk_widget_set_sensitive(ui.ray_ao_filter, vulkan && ray && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_ao)) &&
        (backend->ray_ao_filter || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_ao_filter))));
    gtk_widget_set_sensitive(ui.ray_gi_filter, vulkan && ray && backend->ray_gi && backend->ray_ao_filter &&
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_gi)) &&
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_ao)) &&
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.ray_ao_filter)));
    const bool fsr = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.fsr_upscale));
    const auto* quality = gtk_combo_box_get_active_id(GTK_COMBO_BOX(ui.fsr_quality));
    gtk_widget_set_sensitive(ui.fsr_quality, vulkan && fsr && backend->fsr_upscale);
    gtk_widget_set_sensitive(ui.render_scale, vulkan && (!fsr || (quality && std::string_view(quality) == "custom")));
    const bool generation = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.fsr_frame_generation));
    const bool temporal = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.temporal_upscale));
    const bool scaled = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ui.render_scale)) < 100;
    // A checked stale option must remain removable even after a driver or backend change.
    gtk_widget_set_sensitive(ui.fsr_upscale, fsr || (vulkan && backend->fsr_upscale && !temporal && ui.pending_msaa == 0));
    gtk_widget_set_sensitive(ui.fsr_frame_generation, generation ||
        (vulkan && fsr && !temporal && ui.pending_msaa == 0 && backend->fsr_frame_generation));
    gtk_widget_set_sensitive(ui.temporal_upscale, vulkan &&
        ((temporal && (scaled || fsr || backend->fsr_upscale)) || (scaled && !fsr && backend->temporal_upscale)));
    gtk_widget_set_sensitive(ui.exposure, vulkan && hdr);
    for (auto* widget : {ui.azimuth, ui.elevation, ui.red, ui.green, ui.blue, ui.strength})
        gtk_widget_set_sensitive(widget, vulkan && light);
    std::string message = available ? backend->hardware : "";
    if (available && !vulkan && !fsr && !generation)
        message += "\nVulkan-only preferences are preserved but inactive in OpenGL.";
    if (vulkan) {
        if (!backend->fsr_upscale && !fsr)
            message += "\nFSR is unavailable in this build or on this GPU.";
        else if (backend->fsr_upscale && !fsr && (ui.pending_msaa != 0 || temporal))
            message += "\nTo enable FSR, set MSAA to 0 and turn off temporal upscaling.";
        else if (fsr && backend->fsr_upscale && !backend->fsr_frame_generation && !generation)
            message += "\nFSR frame generation is unavailable on this configuration.";
        if (!backend->ray) message += "\nHardware ray queries are unavailable. Choose Enhanced for raster rendering.";
        if (!ray) message += "\nRay effects are inactive while ray tracing is off.";
        if (ray && !ui.rt_quality)
            message += "\nLighting quality is Off: older ray effects only, without character shadows or flash lights.";
        if (ray && !light) message += "\nDirectional shadows require the optional Enhanced directional light.";
        if (ray) message += "\nContact shadows and area lights work independently of directional shadows.";
        if (!hdr) message += "\nExposure is inactive: HDR tone mapping is off.";
        else message += "\nHDR is tone mapped to SDR; this is not HDR10 display output.";
    }
    bool valid = false;
    try { (void)collect(ui, false); valid = true; }
    catch (const std::exception& error) { message += "\n" + std::string(error.what()); }
    gtk_widget_set_sensitive(ui.save, valid);
    gtk_widget_set_sensitive(ui.play, valid);
    gtk_label_set_text(GTK_LABEL(ui.status), message.c_str());
    ui.updating = false;
}

const Backend* preset_backend(const Launcher& ui, GtkWidget* button) {
    const char* preferred = button == ui.original ? "opengl" : "vulkan";
    const Backend* fallback = nullptr;
    for (const auto& backend : ui.backends) {
        if (!backend.available || (button == ui.traced && !backend.ray)) continue;
        if (backend.name == preferred) return &backend;
        if (button != ui.traced) fallback = &backend;
    }
    return fallback;
}

constexpr int balanced_tier = 2;
static_assert(std::string_view(pusu::lighting_tiers[balanced_tier]) == "balanced");

// One lighting tier (rt_quality 1-5), limited to what this backend supports.
void apply_tier(pusu::Settings& settings, const Backend& backend, int quality) {
    const bool fsr = settings.fsr_upscale;
    pusu::apply_lighting_preset(settings, pusu::lighting_tiers.at(static_cast<std::size_t>(quality)));
    settings.ray_shadows &= backend.ray_shadows;
    settings.ray_reflections &= backend.ray_reflections;
    settings.ray_ao &= backend.ray_ao;
    settings.ray_gi &= backend.ray_gi;
    settings.ray_contacts &= backend.ray_contacts;
    settings.ray_area_lights &= backend.ray_area_lights;
    settings.ray_ao_filter &= settings.ray_ao && backend.ray_ao_filter;
    settings.ray_gi_filter &= settings.ray_gi && settings.ray_ao_filter;
    settings.ray_gi_second_bounce &= settings.ray_gi;
    settings.bloom &= backend.bloom;
    settings.hdr_tonemapping &= backend.hdr_tonemapping;
    // FSR replaces temporal upscaling. With neither, a reduced scale would only blur the image.
    if (fsr || !backend.temporal_upscale) settings.temporal_upscale = false;
    if (!fsr && !backend.temporal_upscale) settings.render_scale = 100;
}

// Show the lighting fields of the given settings. The caller holds ui.updating
// and calls update_backend afterwards.
void show_lighting(Launcher& ui, const pusu::Settings& settings) {
    auto set = [](GtkWidget* widget, bool active) { gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), active); };
    ui.rt_quality = settings.rt_quality;
    ui.rt_samples = settings.rt_samples;
    ui.rt_volume = settings.rt_volume;
    ui.lighting_bounce = settings.lighting_bounce;
    // Reference (5) has no entry of its own and shows as Ultra.
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui.lighting), std::min(settings.rt_quality, 4));
    ui.pending_msaa = settings.msaa;
    ui.sampled_backend.clear();
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(ui.render_scale), settings.render_scale);
    g_object_set_data(G_OBJECT(ui.render_scale), "edited", nullptr);
    set(ui.temporal_upscale, settings.temporal_upscale);
    set(ui.bloom, settings.bloom);
    set(ui.hdr, settings.hdr_tonemapping);
    set(ui.ray, settings.ray_tracing);
    set(ui.ray_shadows, settings.ray_shadows);
    set(ui.ray_reflections, settings.ray_reflections);
    set(ui.ray_ao, settings.ray_ao);
    set(ui.ray_ao_filter, settings.ray_ao_filter);
    set(ui.ray_contacts, settings.ray_contacts);
    set(ui.ray_gi, settings.ray_gi);
    set(ui.ray_gi_second_bounce, settings.ray_gi_second_bounce);
    set(ui.ray_gi_filter, settings.ray_gi_filter);
    set(ui.ray_area_lights, settings.ray_area_lights);
    set(ui.ray_caster_shadows, settings.ray_caster_shadows);
    set(ui.ray_dynamic_lights, settings.ray_dynamic_lights);
}

// The user picked a Lighting quality or switched ray tracing on. Off keeps the
// ray effect choices and only returns to the legacy path.
void select_lighting(Launcher& ui, int quality) {
    const auto* backend = selected(ui);
    if (!backend || quality < 0) return;
    if (quality == 0) {
        ui.rt_quality = 0;
        update_backend(ui);
        return;
    }
    auto settings = ui.settings;
    settings.fsr_upscale = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.fsr_upscale)) != 0;
    apply_tier(settings, *backend, quality);
    ui.updating = true;
    show_lighting(ui, settings);
    ui.updating = false;
    update_backend(ui);
}

void apply_preset(Launcher& ui, GtkWidget* button) {
    if (ui.querying || ui.update_busy) return;
    auto settings = ui.settings;
    if (button != ui.restore) {
        const auto* backend = preset_backend(ui, button);
        if (!backend) return;
        const bool enhanced = button != ui.original;
        settings.renderer = backend->name;
        settings.msaa = 0;
        for (int samples : backend->msaa_values)
            if (enhanced && samples <= 4) settings.msaa = samples;
        settings.anisotropy = enhanced ? backend->anisotropy_values.back() : 1;
        settings.render_scale = 100;
        settings.temporal_upscale = false;
        settings.fsr_upscale = settings.fsr_frame_generation = false;
        settings.gamma = 1;
        settings.bloom = enhanced && backend->bloom;
        settings.water_quality = enhanced ? 1 : 0;
        settings.hdr_tonemapping = enhanced && backend->hdr_tonemapping;
        settings.exposure_ev = 0;
        settings.virtual_light_enabled = false;
        // The original freezes a body in its last dying frame.
        settings.ragdolls = enhanced;
        settings.ray_tracing = settings.ray_shadows = settings.ray_reflections = false;
        settings.ray_ao = settings.ray_ao_filter = settings.ray_contacts = false;
        settings.ray_gi = settings.ray_gi_second_bounce = settings.ray_gi_filter = false;
        settings.ray_area_lights = false;
        // Raster presets leave the legacy value, so switching ray tracing on later starts at Balanced.
        settings.rt_quality = 0;
        if (button == ui.original) settings.ray_caster_shadows = settings.ray_dynamic_lights = false;
        // Ray-Traced is the Balanced lighting tier on top of the Enhanced filtering choices.
        if (button == ui.traced) apply_tier(settings, *backend, balanced_tier);
    }
    // Leave UI artwork, resolution, refresh, VSync, audio, input, FOV and lamp parameters alone.
    ui.updating = true;
    ui.pending_anisotropy = settings.anisotropy;
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(ui.renderer), settings.renderer.c_str());
    show_lighting(ui, settings);
    auto set = [](GtkWidget* widget, bool active) { gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), active); };
    auto number = [](GtkWidget* widget, double value) {
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget), value);
        g_object_set_data(G_OBJECT(widget), "edited", nullptr);
    };
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(ui.fsr_quality), settings.fsr_quality.c_str());
    number(ui.gamma, settings.gamma);
    number(ui.exposure, settings.exposure_ev);
    set(ui.fsr_upscale, settings.fsr_upscale);
    set(ui.fsr_frame_generation, settings.fsr_frame_generation);
    set(ui.water, settings.water_quality != 0);
    set(ui.light, settings.virtual_light_enabled);
    set(ui.ragdolls, settings.ragdolls);
    ui.updating = false;
    update_backend(ui);
}

void select_mode(Launcher& ui) {
    const int mode = gtk_combo_box_get_active(GTK_COMBO_BOX(ui.mode));
    if (mode >= 2) {
        const auto& selected = ui.exclusive.at(mode - 2);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(ui.width), selected.width);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(ui.height), selected.height);
    }
    gtk_widget_set_sensitive(ui.width, mode == 0);
    gtk_widget_set_sensitive(ui.height, mode == 0);
}

void display_modes(Launcher& ui, bool initial) {
    auto* combo = GTK_COMBO_BOX_TEXT(ui.mode);
    int selected = initial ? int(ui.settings.fullscreen) : gtk_combo_box_get_active(GTK_COMBO_BOX(ui.mode));
    if (initial && ui.settings.fullscreen && ui.settings.refresh_hz) selected = -1;
    if (selected >= 2) selected = 1;
    gtk_combo_box_text_remove_all(combo);
    gtk_combo_box_text_append_text(combo, "Windowed");
    gtk_combo_box_text_append_text(combo, "Borderless desktop");
    ui.exclusive.clear();
    const int index = gtk_combo_box_get_active(GTK_COMBO_BOX(ui.display)) - 1;
    if (index >= -1 && !ui.displays.empty()) {
        for (const auto& mode : ui.displays.at(std::max(0, index)).modes) {
            if (mode.refresh_hz <= 0 || mode.width < 320 || mode.height < 200 ||
                mode.width > 16384 || mode.height > 16384) continue;
            const auto label = std::to_string(mode.width) + " × " + std::to_string(mode.height)
                + " at " + std::to_string(mode.refresh_hz) + " Hz";
            gtk_combo_box_text_append_text(combo, label.c_str());
            if (initial && ui.settings.fullscreen && mode == pusu::DisplayMode{
                    ui.settings.width, ui.settings.height, ui.settings.refresh_hz})
                selected = static_cast<int>(ui.exclusive.size()) + 2;
            ui.exclusive.push_back(mode);
        }
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), selected);
    select_mode(ui);
}

void persist(Launcher& ui, bool play) {
    if (ui.querying || ui.update_busy) return;
    try {
        auto settings = collect(ui);
        if (!fs::is_directory(ui.data)) throw std::runtime_error("Game data directory does not exist: " + ui.data.string());
        pusu::write_settings(ui.settings_path, settings);
        ui.settings = settings;
        if (play) {
            std::string binary = ui.executable.string(), data = ui.data.string(), config = ui.settings_path.string();
            gchar* arguments[] = {binary.data(), const_cast<gchar*>("--data"), data.data(),
                const_cast<gchar*>("--settings"), config.data(), const_cast<gchar*>("--renderer"), settings.renderer.data(), nullptr};
            GError* error = nullptr;
            if (!g_spawn_async(nullptr, arguments, nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, &error)) {
                std::string message = error->message;
                g_error_free(error);
                throw std::runtime_error("Cannot start the native game: " + message);
            }
            gtk_label_set_text(GTK_LABEL(ui.status), "Settings saved. Native Pusu game launched.");
        } else gtk_label_set_text(GTK_LABEL(ui.status), "Settings saved to the selected settings file.");
    } catch (const std::exception& error) { show_error(ui, error.what()); }
}

void discover_worker(GTask* task, gpointer, gpointer data, GCancellable*) {
    auto& ui = *static_cast<Launcher*>(data);
    try {
        auto result = std::make_unique<std::vector<Backend>>(discover(ui.executable));
        g_task_return_pointer(task, result.release(), [](gpointer pointer) { delete static_cast<std::vector<Backend>*>(pointer); });
    } catch (const std::exception& error) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", error.what());
    } catch (...) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Unknown native renderer discovery failure");
    }
}

void discover_complete(GObject*, GAsyncResult* result, gpointer data) {
    auto& ui = *static_cast<Launcher*>(data);
    ui.querying = false;
    GError* error = nullptr;
    gtk_widget_set_sensitive(ui.check_update, !ui.update_busy);
    std::unique_ptr<std::vector<Backend>> backends(static_cast<std::vector<Backend>*>(g_task_propagate_pointer(G_TASK(result), &error)));
    if (!backends) {
        gtk_label_set_text(GTK_LABEL(ui.status), error->message);
        show_error(ui, error->message);
        g_error_free(error);
        return;
    }
    ui.backends = std::move(*backends);
    for (auto* button : {ui.original, ui.enhanced, ui.traced})
        gtk_widget_set_sensitive(button, preset_backend(ui, button) != nullptr);
    for (const auto& backend : ui.backends) {
        const auto label = backend.name + (backend.available ? "" : " — unavailable on this hardware");
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ui.renderer), backend.name.c_str(), label.c_str());
    }
    set_settings_sensitive(ui, true);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(ui.renderer), ui.settings.renderer.c_str());
    update_backend(ui);
    gtk_widget_grab_focus(ui.original);
}

struct UpdateJob {
    Launcher* ui;
    std::optional<pusu::Release> release;
    fs::path destination, data, settings;
};

void update_worker(GTask* task, gpointer, gpointer value, GCancellable*) {
    auto& job = *static_cast<UpdateJob*>(value);
    try {
        if (job.release) {
            pusu::apply_release_and_restart(*job.release, job.destination, job.data, job.settings,
                [ui = job.ui](double fraction, std::string_view message) {
                    std::lock_guard lock(ui->update_mutex);
                    ui->update_fraction = std::clamp(fraction, 0.0, 1.0);
                    ui->update_message = message;
                });
        } else {
            auto release = std::make_unique<pusu::Release>(pusu::latest_release());
            g_task_return_pointer(task, release.release(), [](gpointer pointer) { delete static_cast<pusu::Release*>(pointer); });
        }
    } catch (const std::exception& error) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", error.what());
    } catch (...) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Unknown GitHub update failure");
    }
}

void update_complete(GObject*, GAsyncResult* result, gpointer value) {
    auto& ui = *static_cast<Launcher*>(value);
    GError* error = nullptr;
    std::unique_ptr<pusu::Release> release(static_cast<pusu::Release*>(g_task_propagate_pointer(G_TASK(result), &error)));
    ui.update_busy = false;
    set_settings_sensitive(ui, !ui.querying);
    gtk_widget_set_sensitive(ui.check_update, !ui.querying);
    update_backend(ui);
    if (error) {
        gtk_label_set_text(GTK_LABEL(ui.update_status), error->message);
        show_error(ui, error->message);
        g_error_free(error);
    } else if (release) {
        ui.release = std::move(*release);
        const auto message = ui.release->version > pusu::current_release_version()
            ? "Stable " + ui.release->tag + " is available. Download/install replaces only the owned runtime and restarts this launcher."
            : "Installed v" PUSU_VERSION "-linux is current or newer than the latest stable release (" + ui.release->tag + ").";
        gtk_label_set_text(GTK_LABEL(ui.update_status), message.c_str());
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(ui.update_progress), 0);
    }
    gtk_widget_set_sensitive(ui.install_update, ui.release && ui.release->version > pusu::current_release_version());
}

void start_update(Launcher& ui, bool install) {
    if (ui.querying || ui.update_busy || (install && (!ui.release || ui.release->version <= pusu::current_release_version()))) return;
    try {
        auto job = std::make_unique<UpdateJob>();
        job->ui = &ui;
        if (install) job->release = ui.release;
        job->destination = pusu::executable_directory().parent_path();
        job->data = ui.data;
        job->settings = ui.settings_path;
        ui.update_busy = true;
        if (install) {
            auto* dialog = gtk_message_dialog_new(GTK_WINDOW(ui.window), GTK_DIALOG_MODAL,
                GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL,
                "Download and install %s from GitHub?\nClose all Pusu game instances first. Assets, saved games, settings and shortcuts are retained. This launcher restarts after installation; unsaved control edits are not saved.",
                ui.release->tag.c_str());
            const auto response = gtk_dialog_run(GTK_DIALOG(dialog));
            gtk_widget_destroy(dialog);
            if (response != GTK_RESPONSE_OK) { ui.update_busy = false; return; }
        } else ui.release.reset();
        set_settings_sensitive(ui, false);
        for (auto* widget : {ui.save, ui.play, ui.check_update, ui.install_update})
            gtk_widget_set_sensitive(widget, FALSE);
        {
            std::lock_guard lock(ui.update_mutex);
            ui.update_fraction = 0;
            ui.update_message = install ? "Preparing stable GitHub update…" : "Checking the latest stable GitHub release…";
            gtk_label_set_text(GTK_LABEL(ui.update_status), ui.update_message.c_str());
        }
        auto* task = g_task_new(nullptr, nullptr, update_complete, &ui);
        g_task_set_task_data(task, job.release(), [](gpointer pointer) { delete static_cast<UpdateJob*>(pointer); });
        g_task_run_in_thread(task, update_worker);
        g_object_unref(task);
    } catch (const std::exception& error) {
        ui.update_busy = false;
        set_settings_sensitive(ui, !ui.querying);
        gtk_widget_set_sensitive(ui.check_update, !ui.querying);
        gtk_widget_set_sensitive(ui.install_update, ui.release && ui.release->version > pusu::current_release_version());
        update_backend(ui);
        show_error(ui, error.what());
    }
}

// Launcher-only styling on top of the shared setup stylesheet: the game's pale menu rail with its
// condensed page names, the translucent settings panel, preset cards and the red Play button.
constexpr const char* launcher_css = R"css(
.pusu button.nav { background-color: transparent; background-image: none; border: none; box-shadow: none;
  padding: 3px 14px 3px 20px; color: #59595c; border-radius: 6px; }
.pusu button.nav:hover { color: #262628; background-color: rgba(255, 255, 255, 0.22); }
.pusu button.nav.active { color: #111111; }
.pusu button.nav:focus { outline: 2px solid @pusu_blood; outline-offset: -2px; }
.pusu button.nav label { color: inherit; font-family: Oswald, "Bebas Neue", "Fira Sans Condensed", "Roboto Condensed",
  "Liberation Sans Narrow", "DejaVu Sans Condensed", sans-serif; font-weight: 800; font-size: 21pt; }
.pusu .version { color: #5a5a5c; font-weight: bold; font-size: 9pt; }
.pusu scrolledwindow.panel { background-color: rgba(30, 30, 32, 0.86); border-radius: 16px; }
.pusu .section-head { color: @pusu_text; margin-top: 10px; }
.pusu label.section-head { font-size: 15pt; font-weight: bold; }
.pusu .lede { color: @pusu_text_dim; }
.pusu button.card { background-color: rgba(12, 12, 14, 0.84); border: 2px solid transparent; border-radius: 12px;
  padding: 6px 6px 14px 6px; color: @pusu_text; }
.pusu button.card:hover { background-color: rgba(26, 26, 28, 0.92); border-color: rgba(168, 15, 15, 0.75); }
.pusu button.card:focus { border-color: #c21414; outline: none; }
.pusu button.card:disabled { color: rgba(236, 236, 236, 0.40); background-color: rgba(12, 12, 14, 0.55); }
.pusu button.card label.card-title { font-size: 13pt; font-weight: bold; }
.pusu .badge { background-color: @pusu_blood; color: #ffffff; border-radius: 5px; padding: 1px 8px; font-weight: bold; }
.pusu button.card:disabled .badge { background-color: rgba(142, 0, 0, 0.35); color: rgba(255, 255, 255, 0.5); }
.pusu .card-text { color: @pusu_text_dim; font-size: 9.5pt; }
.pusu button.card:disabled .card-text { color: rgba(180, 180, 182, 0.45); }
.pusu button.quiet { background-color: transparent; border-color: rgba(255, 255, 255, 0.18); }
.pusu button.quiet:hover { background-color: rgba(255, 255, 255, 0.08); }
.pusu .footer { background-color: rgba(10, 10, 12, 0.82); border-radius: 14px; padding: 12px 14px 12px 20px; }
.pusu .footer label.status { color: #d4d4d4; font-size: 9.5pt; }
.pusu button.play { min-height: 58px; min-width: 240px; padding: 0 18px; }
.pusu button.save { min-height: 46px; min-width: 190px; padding: 0 14px; }
.pusu button.play label, .pusu button.save label { font-family: Oswald, "Bebas Neue", "Fira Sans Condensed", "Roboto Condensed",
  "Liberation Sans Narrow", "DejaVu Sans Condensed", sans-serif; font-weight: 800; font-size: 17pt; }
.pusu button.save label { font-size: 13pt; }
)css";

constexpr double blood_red = 142.0 / 255.0;

struct GameText { const pusu::BitmapFont* font; std::string text; double px; bool marker; };

gboolean draw_game_text(GtkWidget* widget, cairo_t* cr, gpointer data) {
    const auto& text = *static_cast<GameText*>(data);
    auto* style = gtk_widget_get_style_context(widget);
    GdkRGBA colour;
    gtk_style_context_get_color(style, gtk_style_context_get_state(style), &colour);
    const double height = gtk_widget_get_allocated_height(widget);
    double x = 0;
    if (text.marker) {
        // The game's red menu arrow marks the page that is shown.
        auto* parent = gtk_widget_get_parent(widget);
        if (parent && gtk_style_context_has_class(gtk_widget_get_style_context(parent), "active")) {
            const double size = text.px * .42, top = (height - size) / 2;
            cairo_move_to(cr, 0, top);
            cairo_line_to(cr, size * .9, top + size / 2);
            cairo_line_to(cr, 0, top + size);
            cairo_close_path(cr);
            cairo_set_source_rgb(cr, blood_red, 0, 0);
            cairo_fill(cr);
        }
        x = text.px * .62;
    }
    gdk_cairo_set_source_rgba(cr, &colour);
    text.font->draw(cr, text.text, x, (height - text.px) / 2, text.px);
    return FALSE;
}

// Text set in an original menu font, coloured by CSS, when the player's data holds every glyph; else null.
GtkWidget* game_text(const pusu::BitmapFont& font, std::string text, double px, bool marker = false) {
    if (!font.covers(text)) return nullptr;
    auto* area = gtk_drawing_area_new();
    const double marker_width = marker ? px * .62 : 0;
    gtk_widget_set_size_request(area, int(std::ceil(font.width(text, px) + marker_width)) + 2, int(std::ceil(px)) + 2);
    g_signal_connect_data(area, "draw", G_CALLBACK(draw_game_text), new GameText{&font, std::move(text), px, marker},
        [](gpointer value, GClosure*) { delete static_cast<GameText*>(value); }, GConnectFlags(0));
    return area;
}

void add_class(GtkWidget* widget, const char* name) {
    gtk_style_context_add_class(gtk_widget_get_style_context(widget), name);
}

std::string without_underscores(const char* mnemonic) {
    std::string text;
    for (const char* c = mnemonic; *c; ++c) if (*c != '_') text += *c;
    return text;
}

guint mnemonic_key(const char* mnemonic) {
    const char* mark = std::strchr(mnemonic, '_');
    return mark && mark[1] ? gdk_keyval_to_lower(gdk_unicode_to_keyval(g_utf8_get_char(mark + 1))) : GDK_KEY_VoidSymbol;
}

// A button that shows `display` in the game heading font but keeps `mnemonic` as name and shortcut.
GtkWidget* game_button(Launcher& ui, const char* mnemonic, const char* display, double px, std::initializer_list<const char*> classes) {
    GtkWidget* button;
    if (auto* text = game_text(ui.art.heading, display, px)) {
        button = gtk_button_new();
        gtk_widget_set_halign(text, GTK_ALIGN_CENTER);
        gtk_container_add(GTK_CONTAINER(button), text);
        atk_object_set_name(gtk_widget_get_accessible(button), without_underscores(mnemonic).c_str());
        gtk_window_add_mnemonic(GTK_WINDOW(ui.window), mnemonic_key(mnemonic), button);
    } else {
        button = gtk_button_new_with_mnemonic(mnemonic);
    }
    for (const char* name : classes) add_class(button, name);
    return button;
}

void show_page(Launcher& ui, std::size_t index) {
    ui.current_page = index;
    for (std::size_t i = 0; i < ui.pages.size(); ++i) gtk_widget_set_visible(ui.pages[i], i == index);
    for (std::size_t i = 0; i < ui.nav.size(); ++i) {
        auto* style = gtk_widget_get_style_context(ui.nav[i]);
        if (i == index) gtk_style_context_add_class(style, "active");
        else gtk_style_context_remove_class(style, "active");
        gtk_widget_queue_draw(ui.nav[i]);
    }
}

std::size_t page_index(const Launcher& ui, GtkWidget* page) {
    return std::size_t(std::find(ui.pages.begin(), ui.pages.end(), page) - ui.pages.begin());
}

// A navigation entry plus its scrolling panel page; settings pages are disabled during discovery.
void begin_page(Launcher& ui, const char* title, const char* name, bool settings) {
    auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    add_class(scroll, "panel");
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(box, 14);
    gtk_widget_set_margin_bottom(box, 24);
    gtk_widget_set_margin_start(box, 28);
    gtk_widget_set_margin_end(box, 28);
    gtk_container_add(GTK_CONTAINER(scroll), box);
    gtk_box_pack_start(GTK_BOX(ui.pages_box), scroll, TRUE, TRUE, 0);
    ui.pages.push_back(scroll);
    if (settings) ui.settings_pages.push_back(scroll);
    ui.page = scroll;
    ui.page_box = box;
    ui.section = nullptr;
    auto* button = gtk_button_new();
    add_class(button, "nav");
    if (auto* text = game_text(ui.art.heading, title, 34, true)) {
        gtk_widget_set_halign(text, GTK_ALIGN_START);
        gtk_container_add(GTK_CONTAINER(button), text);
    } else {
        auto* label = gtk_label_new(title);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_container_add(GTK_CONTAINER(button), label);
    }
    atk_object_set_name(gtk_widget_get_accessible(button), name);
    g_object_set_data(G_OBJECT(button), "page", GSIZE_TO_POINTER(ui.pages.size() - 1));
    g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer value) {
        show_page(*static_cast<Launcher*>(value), GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(source), "page")));
    }), &ui);
    gtk_box_pack_start(GTK_BOX(ui.nav_box), button, FALSE, FALSE, 0);
    ui.nav.push_back(button);
}

// A section heading in the game's sub-heading font, followed by the rows added after it.
void section(Launcher& ui, const char* title) {
    GtkWidget* head = game_text(ui.art.subheading, title, 26);
    if (head) {
        auto* accessible = gtk_widget_get_accessible(head);
        atk_object_set_role(accessible, ATK_ROLE_HEADING);
        atk_object_set_name(accessible, title);
    } else {
        head = gtk_label_new(title);
        gtk_label_set_xalign(GTK_LABEL(head), 0);
    }
    gtk_widget_set_halign(head, GTK_ALIGN_START);
    add_class(head, "section-head");
    gtk_box_pack_start(GTK_BOX(ui.page_box), head, FALSE, FALSE, 0);
    ui.section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_pack_start(GTK_BOX(ui.page_box), ui.section, FALSE, FALSE, 0);
}

gboolean draw_backdrop(GtkWidget* widget, cairo_t* cr, gpointer value) {
    const auto& art = static_cast<Launcher*>(value)->art;
    const double w = gtk_widget_get_allocated_width(widget), h = gtk_widget_get_allocated_height(widget);
    constexpr double rail = 300;
    if (art.backdrop) {
        cairo_set_source_rgb(cr, .05, .05, .055);
        cairo_paint(cr);
        pusu::paint_cover(cr, art.backdrop.get(), art.backdrop_band, 0, 0, w, h, .62);
    } else {
        // No artwork: the menu's paper grey, so the dark page names stay readable.
        auto* paper = cairo_pattern_create_linear(0, 0, 0, h);
        cairo_pattern_add_color_stop_rgb(paper, 0, .80, .80, .80);
        cairo_pattern_add_color_stop_rgb(paper, 1, .62, .62, .63);
        cairo_set_source(cr, paper);
        cairo_paint(cr);
        cairo_pattern_destroy(paper);
    }
    // Pale behind the page names (like the menu's left side), a dark wash behind the settings.
    auto* wash = cairo_pattern_create_linear(0, 0, w, 0);
    cairo_pattern_add_color_stop_rgba(wash, 0, 1, 1, 1, .45);
    cairo_pattern_add_color_stop_rgba(wash, rail * .55 / w, 1, 1, 1, .16);
    cairo_pattern_add_color_stop_rgba(wash, rail / w, .05, .05, .055, 0);
    cairo_pattern_add_color_stop_rgba(wash, std::min(1.0, (rail + 160) / w), .05, .05, .055, .40);
    cairo_pattern_add_color_stop_rgba(wash, 1, .05, .05, .055, .46);
    cairo_set_source(cr, wash);
    cairo_paint(cr);
    cairo_pattern_destroy(wash);
    auto* vignette = cairo_pattern_create_radial(w * .55, h * .5, std::min(w, h) * .42, w * .55, h * .5, std::hypot(w, h) * .62);
    cairo_pattern_add_color_stop_rgba(vignette, 0, 0, 0, 0, 0);
    cairo_pattern_add_color_stop_rgba(vignette, 1, 0, 0, 0, .42);
    cairo_set_source(cr, vignette);
    cairo_paint(cr);
    cairo_pattern_destroy(vignette);
    return FALSE;
}

gboolean draw_logo(GtkWidget*, cairo_t* cr, gpointer value) {
    const auto& art = static_cast<Launcher*>(value)->art;
    if (art.logo) pusu::paint_cover(cr, art.logo.get(), art.logo_band, 16, -16, 240, 240);
    return FALSE;
}

struct Thumbnail { const pusu::LauncherArt* art; std::size_t index; };

gboolean draw_thumbnail(GtkWidget* widget, cairo_t* cr, gpointer value) {
    const auto& thumb = *static_cast<Thumbnail*>(value);
    const double w = gtk_widget_get_allocated_width(widget), h = gtk_widget_get_allocated_height(widget);
    pusu::rounded_rectangle(cr, 0, 0, w, h, 8);
    cairo_clip(cr);
    cairo_set_source_rgb(cr, .10, .10, .11);
    cairo_paint(cr);
    if (const auto& surface = thumb.art->thumbnails[thumb.index])
        pusu::paint_cover(cr, surface.get(), thumb.art->thumbnail_bands[thumb.index], 0, 0, w, h);
    if (!gtk_widget_is_sensitive(widget)) {
        cairo_set_source_rgba(cr, 0, 0, 0, .6);
        cairo_paint(cr);
    }
    return FALSE;
}

// Preset card: an in-game scene, the shortcut digit, the preset name and its existing description.
GtkWidget* preset_card(Launcher& ui, std::size_t index, const char* key, const char* title, const char* help) {
    auto* button = gtk_button_new();
    add_class(button, "card");
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    auto* thumb = gtk_drawing_area_new();
    gtk_widget_set_size_request(thumb, 180, 150);
    g_signal_connect_data(thumb, "draw", G_CALLBACK(draw_thumbnail), new Thumbnail{&ui.art, index},
        [](gpointer data, GClosure*) { delete static_cast<Thumbnail*>(data); }, GConnectFlags(0));
    gtk_box_pack_start(GTK_BOX(box), thumb, FALSE, FALSE, 0);
    auto* head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(head, 8);
    auto* badge = gtk_label_new(key);
    add_class(badge, "badge");
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(head), badge, FALSE, FALSE, 0);
    GtkWidget* name = game_text(ui.art.subheading, title, 25);
    if (!name) {
        name = gtk_label_new(title);
        add_class(name, "card-title");
    }
    gtk_widget_set_valign(name, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(head), name, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);
    auto* text = gtk_label_new(help);
    add_class(text, "card-text");
    gtk_label_set_line_wrap(GTK_LABEL(text), TRUE);
    gtk_label_set_xalign(GTK_LABEL(text), 0);
    gtk_label_set_max_width_chars(GTK_LABEL(text), 28);
    gtk_widget_set_margin_start(text, 8);
    gtk_widget_set_margin_end(text, 8);
    gtk_box_pack_start(GTK_BOX(box), text, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(button), box);
    gtk_widget_set_tooltip_text(button, help);
    const std::string accessible = std::string(key) + " " + title;
    atk_object_set_name(gtk_widget_get_accessible(button), accessible.c_str());
    const guint keyval = gdk_unicode_to_keyval(static_cast<unsigned char>(key[0]));
    gtk_window_add_mnemonic(GTK_WINDOW(ui.window), keyval, button);
    ui.mnemonics.push_back({keyval, button, ui.page});
    g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
        apply_preset(*static_cast<Launcher*>(data), GTK_WIDGET(source));
    }), &ui);
    return button;
}

gboolean launcher_key(GtkWidget* window, GdkEventKey* event, gpointer value) {
    auto& ui = *static_cast<Launcher*>(value);
    if (event->keyval == GDK_KEY_Escape) { gtk_window_close(GTK_WINDOW(window)); return TRUE; }
    const auto modifiers = event->state & gtk_accelerator_get_default_mod_mask();
    const std::size_t current = ui.current_page;
    if (modifiers == GDK_CONTROL_MASK && (event->keyval == GDK_KEY_Page_Up || event->keyval == GDK_KEY_Page_Down)) {
        const std::size_t next = (current + (event->keyval == GDK_KEY_Page_Down ? 1 : ui.pages.size() - 1)) % ui.pages.size();
        show_page(ui, next);
        gtk_widget_grab_focus(ui.nav[next]);
        return TRUE;
    }
    // Alt shortcuts keep reaching controls on pages that are not shown: switch there, then activate.
    if (modifiers == GDK_MOD1_MASK) {
        const guint key = gdk_keyval_to_lower(event->keyval);
        GtkWidget* shown = ui.pages[current];
        const Launcher::Mnemonic* hidden = nullptr;
        for (const auto& mnemonic : ui.mnemonics) {
            if (mnemonic.keyval != key || !gtk_widget_is_sensitive(mnemonic.target)) continue;
            if (!mnemonic.page || mnemonic.page == shown) return FALSE;
            if (!hidden) hidden = &mnemonic;
        }
        if (hidden) {
            show_page(ui, page_index(ui, hidden->page));
            gtk_widget_mnemonic_activate(hidden->target, FALSE);
            return TRUE;
        }
    }
    return FALSE;
}

int graphical_launcher(Launcher& ui) {
    const auto schemas = pusu::executable_directory() / "../share/glib-2.0/schemas";
    if (fs::is_directory(schemas)) g_setenv("GSETTINGS_SCHEMA_DIR", schemas.c_str(), TRUE);
    const auto thai_dictdir = pusu::executable_directory() / "../share/libthai";
    if (fs::is_regular_file(thai_dictdir / "thbrk.tri")) g_setenv("LIBTHAI_DICTDIR", thai_dictdir.c_str(), TRUE);
    ui.displays = pusu::display_catalog();
    if (!gtk_init_check(nullptr, nullptr)) throw std::runtime_error("Cannot open a graphical display for the Pusu settings launcher.");
    ui.settings = pusu::read_settings(ui.settings_path);
    ui.pending_msaa = ui.settings.msaa;
    ui.pending_anisotropy = ui.settings.anisotropy;
    ui.rt_quality = ui.settings.rt_quality;
    ui.rt_samples = ui.settings.rt_samples;
    ui.rt_volume = ui.settings.rt_volume;
    ui.lighting_bounce = ui.settings.lighting_bounce;
    ui.art = pusu::LauncherArt::load(ui.data, pusu::executable_directory().parent_path() / "share/pusu");
    ui.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(ui.window), "Pusu — Native Game Settings");
    gtk_window_set_default_size(GTK_WINDOW(ui.window), 1240, 800);
    pusu::install_setup_style(ui.window, launcher_css);
    auto* root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_container_add(GTK_CONTAINER(ui.window), root);
    g_signal_connect(root, "draw", G_CALLBACK(draw_backdrop), &ui);
    auto* rail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(rail, 300, -1);
    gtk_box_pack_start(GTK_BOX(root), rail, FALSE, FALSE, 0);
    auto* logo = gtk_drawing_area_new();
    gtk_widget_set_size_request(logo, 300, 206);
    atk_object_set_name(gtk_widget_get_accessible(logo), "Original Pusu game artwork");
    g_signal_connect(logo, "draw", G_CALLBACK(draw_logo), &ui);
    gtk_box_pack_start(GTK_BOX(rail), logo, FALSE, FALSE, 0);
    ui.nav_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(ui.nav_box, 14);
    gtk_widget_set_margin_end(ui.nav_box, 24);
    gtk_box_pack_start(GTK_BOX(rail), ui.nav_box, FALSE, FALSE, 0);
    auto* version = gtk_label_new("v" PUSU_VERSION "-linux");
    add_class(version, "version");
    gtk_label_set_xalign(GTK_LABEL(version), 0);
    gtk_widget_set_margin_start(version, 56);
    gtk_widget_set_margin_bottom(version, 22);
    gtk_box_pack_end(GTK_BOX(rail), version, FALSE, FALSE, 0);
    auto* main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_top(main, 30);
    gtk_widget_set_margin_bottom(main, 24);
    gtk_widget_set_margin_end(main, 32);
    gtk_box_pack_start(GTK_BOX(root), main, TRUE, TRUE, 0);
    ui.pages_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(ui.pages_box, TRUE);
    gtk_box_pack_start(GTK_BOX(main), ui.pages_box, TRUE, TRUE, 0);

    begin_page(ui, "PRESETS", "Presets", true);
    section(ui, "Graphics presets");
    auto* lede = gtk_label_new("Apply a starting point, adjust individual controls, then Save or Play.");
    add_class(lede, "lede");
    gtk_label_set_xalign(GTK_LABEL(lede), 0);
    gtk_label_set_line_wrap(GTK_LABEL(lede), TRUE);
    gtk_box_pack_start(GTK_BOX(ui.section), lede, FALSE, FALSE, 4);
    auto* presets = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_set_homogeneous(GTK_BOX(presets), TRUE);
    gtk_widget_set_tooltip_text(presets, "Apply a starting point, adjust individual controls, then Save or Play.");
    ui.original = preset_card(ui, 0, "1", "Original", "Prefer OpenGL. Use native resolution without added effects or filtering enhancements.");
    ui.enhanced = preset_card(ui, 1, "2", "Enhanced", "Prefer Vulkan raster with supported filtering, MSAA, bloom and tone mapping.");
    ui.traced = preset_card(ui, 2, "3", "Ray-Traced", "Requires Vulkan ray queries. Select Balanced lighting quality with every supported ray effect, without adding a directional light.");
    for (auto* card : {ui.original, ui.enhanced, ui.traced}) gtk_box_pack_start(GTK_BOX(presets), card, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(ui.section), presets, FALSE, FALSE, 6);
    ui.restore = gtk_button_new_with_mnemonic("_0 Restore saved");
    add_class(ui.restore, "quiet");
    gtk_widget_set_halign(ui.restore, GTK_ALIGN_START);
    gtk_widget_set_tooltip_text(ui.restore, "Restore the last saved preset controls. Leave display, input and audio edits unchanged.");
    g_signal_connect(ui.restore, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
        apply_preset(*static_cast<Launcher*>(data), GTK_WIDGET(source));
    }), &ui);
    ui.mnemonics.push_back({GDK_KEY_0, ui.restore, ui.page});
    gtk_box_pack_start(GTK_BOX(ui.section), ui.restore, FALSE, FALSE, 0);
    section(ui, "Game look");
    std::error_code pack_error;
    const bool has_ui_pack = fs::is_regular_file(pusu::executable_directory().parent_path() / "share/pusu/enhanced-ui/font/fonts.lst", pack_error);
    ui.game_ui = combo(ui, "Game U_I:",
        "Choose original or higher-resolution menus and HUD. Graphics presets and renderer changes leave this choice unchanged.");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui.game_ui), has_ui_pack ? "Original" : "Original (Enhanced not installed)");
    if (has_ui_pack) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui.game_ui), "Enhanced");
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui.game_ui), has_ui_pack && ui.settings.enhanced_ui ? 1 : 0);
    gtk_widget_set_sensitive(ui.game_ui, has_ui_pack);

    begin_page(ui, "DISPLAY", "Display", true);
    section(ui, "Screen");
    ui.renderer = combo(ui, "_Renderer:", "Only native game backends reported by pusu-game are listed. Hardware errors are reported without fallback.");
    ui.display = combo(ui, "_Display:", "Automatic uses the default display. Refresh options depend on the display driver.");
    ui.width = number(ui, "Window _width:", 320, 16384, 1, 0, ui.settings.width, "Rendering width in pixels; does not change the desktop display mode.");
    ui.height = number(ui, "Window _height:", 200, 16384, 1, 0, ui.settings.height, "Rendering height in pixels.");
    ui.mode = combo(ui, "Window _mode:", "A refresh rate requests an exclusive fullscreen mode where supported.");
    ui.vsync = toggle(ui, "_Vertical sync:", ui.settings.vsync, "Synchronize presentation if the selected native renderer supports it.");
    ui.fov = number(ui, "Reference field of vie_w:", 45, 130, 1, 1, ui.settings.reference_fov, "Horizontal degrees at 4:3. Widescreen expands horizontally while retaining the vertical field of view.");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui.display), "Automatic");
    for (std::size_t i = 0; i < ui.displays.size(); ++i) {
        const auto& info = ui.displays[i];
        const auto label = std::to_string(i + 1) + ". " + info.name + " (" +
            std::to_string(info.width) + " × " + std::to_string(info.height) + ")";
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui.display), label.c_str());
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui.display), ui.settings.display_index + 1);
    display_modes(ui, true);
    section(ui, "Upscaling");
    ui.render_scale = number(ui, "Vulkan render scale (%):", 50, 100, 1, 0, ui.settings.render_scale,
        "Render the 3D scene at 50–100% of each display dimension. Menus and HUD stay at full resolution.");
    ui.temporal_upscale = toggle(ui, "Temporal upscaling", ui.settings.temporal_upscale,
        "Use recent static surfaces during camera motion below 100% Vulkan render scale. Increases GPU memory use.");
    ui.fsr_upscale = toggle(ui, "FSR upscaling", ui.settings.fsr_upscale,
        "Vulkan only. Turn off MSAA and temporal upscaling first, then choose FSR quality.");
    ui.fsr_quality = combo(ui, "FSR quality:",
        "Native AA uses full resolution. Custom uses the Vulkan render scale above. Other modes use AMD's preset ratios.");
    constexpr std::array labels{"Native AA", "Quality", "Balanced", "Performance", "Ultra Performance", "Custom"};
    static_assert(labels.size() == pusu::fsr_modes.size());
    for (std::size_t i = 0; i < labels.size(); ++i)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ui.fsr_quality), pusu::fsr_modes[i], labels[i]);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(ui.fsr_quality), ui.settings.fsr_quality.c_str());
    ui.fsr_frame_generation = toggle(ui, "FSR frame generation", ui.settings.fsr_frame_generation,
        "Generate intermediate frames. Requires FSR upscaling or Native AA. Simulation rate stays unchanged.");

    begin_page(ui, "IMAGE", "Image", true);
    section(ui, "Image quality");
    ui.msaa = combo(ui, "_Multisample anti-aliasing:", "Only sample counts supported by the selected renderer and hardware are selectable.");
    ui.anisotropy = combo(ui, "_Anisotropic filtering:", "Only filtering levels supported by the selected renderer and hardware are selectable.");
    ui.gamma = number(ui, "_Gamma:", .25, 4, .01, 2, ui.settings.gamma, "Native renderer gamma correction, from 0.25 to 4.");
    ui.bloom = toggle(ui, "_Bloom:", ui.settings.bloom, "Enable bloom only if implemented and supported by the selected renderer.");
    ui.water = toggle(ui, "Enhanced _water (Vulkan):", ui.settings.water_quality != 0,
        "Vulkan only. Reflective, refractive water with depth tint, glints, caustics and ripples. Off draws the original water passes.");
    section(ui, "Tone mapping");
    ui.hdr = toggle(ui, "HDR _tone mapping to SDR:", ui.settings.hdr_tonemapping, "Vulkan floating-point light, exposure, Reinhard tone mapping and display transfer. This is not HDR10 monitor output. Ordinary UI is unlit after tone mapping.");
    ui.exposure = number(ui, "Exposure (_EV):", -8, 8, .125, 6, ui.settings.exposure_ev, "Vulkan HDR exposure multiplier 2^EV; inactive when HDR tone mapping is disabled.");

    begin_page(ui, "LIGHTING", "Lighting", true);
    section(ui, "Ray tracing");
    ui.ray = toggle(ui, "Vulkan hardware _ray tracing:", ui.settings.ray_tracing, "Vulkan-only master preference. Unsupported saved requests require an explicit disable; OpenGL preserves this preference without applying it.");
    ui.lighting = combo(ui, "Lighting quality:",
        "Off keeps the older ray effects. The other choices light the scene with traced shadows and bounce light, and set render scale, samples and the ray effects below. Higher quality costs more GPU time.");
    for (const char* label : {"Off", "Performance", "Balanced", "Quality", "Ultra"})
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui.lighting), label);
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui.lighting), std::min(ui.settings.rt_quality, 4));
    ui.ray_shadows = toggle(ui, "Hardware ray _shadows:", ui.settings.ray_shadows, "Requires the ray tracing master. With Lighting quality Off, only the Enhanced directional light casts them. Other qualities also shadow level lights. Original baked shadows are kept.");
    ui.ray_caster_shadows = toggle(ui, "Character and object shadows", ui.settings.ray_caster_shadows,
        "Characters and moving objects cast ray-traced shadows. Needs a Lighting quality other than Off.");
    ui.ray_reflections = toggle(ui, "Hardware ray re_flections:", ui.settings.ray_reflections, "Requires the ray tracing master. Replaces eligible original captured-cube stages with hardware ray-query reflections; authored probes remain on ray misses.");
    ui.ray_ao = toggle(ui, "Ray-traced ambient occlusion", ui.settings.ray_ao,
        "Use Vulkan ray queries to shade nearby occluded surfaces. Independent of the enhanced directional light.");
    ui.ray_ao_filter = toggle(ui, "Filter ray-traced ambient occlusion", ui.settings.ray_ao_filter,
        "Stabilize occlusion on static surfaces using previous frames. Requires ray-traced ambient occlusion.");
    ui.ray_gi = toggle(ui, "Ray-traced indirect diffuse lighting", ui.settings.ray_gi,
        "Gather one bounce of nearby surface color from game materials and baked lighting.");
    ui.ray_gi_second_bounce = toggle(ui, "Second diffuse bounce", ui.settings.ray_gi_second_bounce,
        "Trace an additional ray at diffuse hits. Requires indirect diffuse lighting and increases GPU cost.");
    ui.ray_gi_filter = toggle(ui, "Filter indirect diffuse lighting", ui.settings.ray_gi_filter,
        "Accumulate diffuse lighting on static surfaces. Requires indirect diffuse lighting and filtered ambient occlusion.");
    ui.ray_contacts = toggle(ui, "Ray-traced contact shadows", ui.settings.ray_contacts,
        "Cast short shadows beneath animated models on nearby floors.");
    ui.ray_area_lights = toggle(ui, "Ray-traced area lights", ui.settings.ray_area_lights,
        "Add light from visible authored emissive windows with distance falloff and occlusion.");
    ui.ray_dynamic_lights = toggle(ui, "Muzzle flash and explosion lights", ui.settings.ray_dynamic_lights,
        "Gunfire and explosions light their surroundings. Needs a Lighting quality other than Off.");
    section(ui, "Added sunlight");
    ui.light = toggle(ui, "_Enhanced directional light:", ui.settings.virtual_light_enabled, "Opt-in new directional light, not a recovered original sun. Baked lighting and shadows are preserved. Hardware ray shadows affect only this added light.");
    ui.azimuth = number(ui, "Light a_zimuth:", 0, 360, 1, 6, ui.settings.virtual_light_azimuth, "Degrees around the original Z-up world: 0 toward +X, 90 toward +Y.");
    ui.elevation = number(ui, "Light ele_vation:", -90, 90, 1, 6, ui.settings.virtual_light_elevation, "Degrees toward the light: +90 toward +Z, -90 toward -Z.");
    ui.red = number(ui, "Light _red:", 0, 1, .01, 6, ui.settings.virtual_light_red, "Added light's linear red component, 0 to 1.");
    ui.green = number(ui, "Light _green:", 0, 1, .01, 6, ui.settings.virtual_light_green, "Added light's linear green component, 0 to 1.");
    ui.blue = number(ui, "Light _blue:", 0, 1, .01, 6, ui.settings.virtual_light_blue, "Added light's linear blue component, 0 to 1.");
    ui.strength = number(ui, "Light s_trength:", 0, 16, .05, 6, ui.settings.virtual_light_strength, "Calibrated added radiance strength, 0 to 16; not an original compiler sun unit.");

    begin_page(ui, "GAMEPLAY", "Gameplay", true);
    section(ui, "Controls");
    ui.sensitivity = number(ui, "Mouse _sensitivity:", -100, 100, .01, 9, ui.settings.mouse_sensitivity, "Original sensitivity slider units: -100..100, neutral 0; fractional values are shown and editable. This is not an angle coefficient. The original controller applies the sensitivity mapping once.");
    ui.gamepad = toggle(ui, "_Gamepad:", ui.settings.gamepad, "Enable the first mapped controller during gameplay.");
    ui.buffer_use = toggle(ui, "Buffer short Use taps", ui.settings.buffer_use,
        "Remember Use presses between movement updates. The action still occurs on release.");
    section(ui, "Physics");
    ui.ragdolls = toggle(ui, "Ragdoll bodies", ui.settings.ragdolls,
        "Dead enemies fall as physical bodies after their dying animation, slide off stairs and react to shots. "
        "Off keeps the original frozen pose.");

    begin_page(ui, "AUDIO", "Audio", true);
    section(ui, "Volume");
    ui.master = number(ui, "Master v_olume:", 0, 1, .01, 2, ui.settings.master_volume, "Overall native audio volume, 0 silent to 1 full volume.");
    ui.sfx = number(ui, "Sound _effects volume:", 0, 1, .01, 2, ui.settings.sfx_volume, "Sound effects and dialogue volume, 0 to 1.");
    ui.music = number(ui, "M_usic volume:", 0, 1, .01, 2, ui.settings.music_volume, "Music volume, 0 to 1.");
    section(ui, "Dialogue");
    ui.restore_dialogue = toggle(ui, "Restore missing opening dialogue", ui.settings.restore_opening_dialogue,
        "Use the matching Turkish recording in the bot directory when the opening script's path is missing.");

    begin_page(ui, "UPDATES", "Updates", false);
    section(ui, "Updates");
    ui.update_status = gtk_label_new("Installed v" PUSU_VERSION "-linux. Updates are checked manually against the public GitHub stable release.");
    gtk_label_set_line_wrap(GTK_LABEL(ui.update_status), TRUE);
    gtk_label_set_selectable(GTK_LABEL(ui.update_status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(ui.update_status), 0);
    gtk_box_pack_start(GTK_BOX(ui.section), ui.update_status, FALSE, FALSE, 4);
    ui.update_progress = gtk_progress_bar_new();
    atk_object_set_name(gtk_widget_get_accessible(ui.update_progress), "GitHub update progress");
    gtk_box_pack_start(GTK_BOX(ui.section), ui.update_progress, FALSE, FALSE, 8);
    auto* update_buttons = gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout(GTK_BUTTON_BOX(update_buttons), GTK_BUTTONBOX_START);
    gtk_box_set_spacing(GTK_BOX(update_buttons), 10);
    ui.check_update = gtk_button_new_with_mnemonic("_Check for updates");
    ui.install_update = gtk_button_new_with_mnemonic("_Download and install update");
    gtk_widget_set_sensitive(ui.check_update, FALSE);
    gtk_widget_set_sensitive(ui.install_update, FALSE);
    gtk_container_add(GTK_CONTAINER(update_buttons), ui.check_update);
    gtk_container_add(GTK_CONTAINER(update_buttons), ui.install_update);
    gtk_box_pack_start(GTK_BOX(ui.section), update_buttons, FALSE, FALSE, 0);
    ui.mnemonics.push_back({GDK_KEY_c, ui.check_update, ui.page});
    ui.mnemonics.push_back({GDK_KEY_d, ui.install_update, ui.page});
    g_signal_connect(ui.check_update, "clicked", G_CALLBACK(+[](GtkButton*, gpointer value) {
        start_update(*static_cast<Launcher*>(value), false);
    }), &ui);
    g_signal_connect(ui.install_update, "clicked", G_CALLBACK(+[](GtkButton*, gpointer value) {
        start_update(*static_cast<Launcher*>(value), true);
    }), &ui);
    show_page(ui, 0);
    set_settings_sensitive(ui, false);

    auto* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    add_class(footer, "footer");
    gtk_box_pack_start(GTK_BOX(main), footer, FALSE, FALSE, 0);
    ui.status = gtk_label_new("Querying native renderers and actual hardware capabilities…");
    add_class(ui.status, "status");
    gtk_label_set_line_wrap(GTK_LABEL(ui.status), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(ui.status), 80);
    gtk_label_set_selectable(GTK_LABEL(ui.status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(ui.status), 0);
    gtk_widget_set_valign(ui.status, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(footer), ui.status, TRUE, TRUE, 0);
    ui.play = game_button(ui, "_Play Pusu", "PLAY PUSU", 34, {"primary", "play"});
    ui.save = game_button(ui, "_Save settings", "SAVE SETTINGS", 24, {"ghost", "save"});
    for (auto* button : {ui.save, ui.play}) gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    gtk_widget_set_sensitive(ui.save, FALSE);
    gtk_widget_set_sensitive(ui.play, FALSE);
    gtk_widget_set_can_default(ui.play, TRUE);
    gtk_window_set_default(GTK_WINDOW(ui.window), ui.play);
    gtk_box_pack_end(GTK_BOX(footer), ui.play, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(footer), ui.save, FALSE, FALSE, 0);
    g_signal_connect(ui.display, "changed", G_CALLBACK(+[](GtkComboBox*, gpointer value) {
        auto& state = *static_cast<Launcher*>(value);
        display_modes(state, false);
        update_backend(state);
    }), &ui);
    g_signal_connect(ui.mode, "changed", G_CALLBACK(+[](GtkComboBox*, gpointer value) {
        auto& state = *static_cast<Launcher*>(value);
        select_mode(state);
        update_backend(state);
    }), &ui);
    g_signal_connect(ui.renderer, "changed", G_CALLBACK(+[](GtkComboBox*, gpointer value) { update_backend(*static_cast<Launcher*>(value)); }), &ui);
    g_signal_connect(ui.fsr_quality, "changed", G_CALLBACK(+[](GtkComboBox*, gpointer value) { update_backend(*static_cast<Launcher*>(value)); }), &ui);
    g_signal_connect(ui.lighting, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer value) {
        auto& state = *static_cast<Launcher*>(value);
        if (state.updating || state.update_busy) return;
        select_lighting(state, gtk_combo_box_get_active(combo));
    }), &ui);
    // Switching ray tracing on from the legacy value selects Balanced. A loaded profile keeps its own value.
    g_signal_connect(ui.ray, "toggled", G_CALLBACK(+[](GtkToggleButton* button, gpointer value) {
        auto& state = *static_cast<Launcher*>(value);
        if (state.updating || state.update_busy || state.rt_quality || !gtk_toggle_button_get_active(button)) return;
        select_lighting(state, balanced_tier);
    }), &ui);
    for (auto* widget : {ui.ray, ui.fsr_upscale, ui.fsr_frame_generation, ui.temporal_upscale, ui.ray_shadows, ui.ray_reflections, ui.ray_ao, ui.ray_gi, ui.ray_gi_second_bounce, ui.ray_gi_filter, ui.ray_contacts, ui.ray_area_lights, ui.ray_ao_filter, ui.ray_caster_shadows, ui.ray_dynamic_lights, ui.hdr, ui.light, ui.vsync, ui.bloom})
        g_signal_connect(widget, "toggled", G_CALLBACK(+[](GtkToggleButton*, gpointer value) {
            update_backend(*static_cast<Launcher*>(value));
        }), &ui);
    for (auto* spin : {ui.gamma, ui.render_scale})
        g_signal_connect(spin, "value-changed", G_CALLBACK(+[](GtkSpinButton*, gpointer value) {
        update_backend(*static_cast<Launcher*>(value));
    }), &ui);
    for (auto* widget : {ui.msaa, ui.anisotropy})
        g_signal_connect(widget, "changed", G_CALLBACK(+[](GtkComboBox* combo, gpointer value) {
            auto& state = *static_cast<Launcher*>(value);
            if (state.updating || state.update_busy) return;
            if (const char* id = gtk_combo_box_get_active_id(combo)) {
                const int sample = std::stoi(id);
                if (GTK_WIDGET(combo) == state.msaa) state.pending_msaa = sample;
                else state.pending_anisotropy = sample;
            }
            update_backend(state);
        }), &ui);
    g_signal_connect(ui.save, "clicked", G_CALLBACK(+[](GtkButton*, gpointer value) { persist(*static_cast<Launcher*>(value), false); }), &ui);
    g_signal_connect(ui.play, "clicked", G_CALLBACK(+[](GtkButton*, gpointer value) { persist(*static_cast<Launcher*>(value), true); }), &ui);
    g_signal_connect(ui.window, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer value) -> gboolean {
        auto& state = *static_cast<Launcher*>(value);
        if (state.querying || state.update_busy) {
            show_error(state, "Native discovery or a GitHub update is still running. Wait for it to finish before closing.");
            return TRUE;
        }
        return FALSE;
    }), &ui);
    g_signal_connect(ui.window, "key-press-event", G_CALLBACK(launcher_key), &ui);
    g_signal_connect(ui.window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) { gtk_main_quit(); }), nullptr);
    guint update_timer = g_timeout_add(100, +[](gpointer value) -> gboolean {
        auto& state = *static_cast<Launcher*>(value);
        if (state.update_busy) {
            std::lock_guard lock(state.update_mutex);
            if (state.update_fraction == 0) gtk_progress_bar_pulse(GTK_PROGRESS_BAR(state.update_progress));
            else gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state.update_progress), state.update_fraction);
            gtk_label_set_text(GTK_LABEL(state.update_status), state.update_message.c_str());
        }
        return G_SOURCE_CONTINUE;
    }, &ui);
    gtk_widget_show_all(ui.window);
    show_page(ui, 0);
    auto* task = g_task_new(nullptr, nullptr, discover_complete, &ui);
    g_task_set_task_data(task, &ui, nullptr);
    g_task_run_in_thread(task, discover_worker);
    g_object_unref(task);
    gtk_main();
    g_source_remove(update_timer);
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        Launcher ui;
        bool data_set = false, settings_set = false;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--help") {
                std::cout << "pusu-launcher [--data DIR] [--settings FILE]\npusu-launcher --version | --check-updates\nNative GTK3 settings launcher; discovers actual backends from the sibling pusu-game.\n";
                return 0;
            }
            if (argument == "--version") {
                std::cout << "pusu-launcher " PUSU_VERSION "\n";
                return 0;
            }
            if (argument == "--check-updates") {
                const auto release = pusu::latest_release();
                std::cout << "Installed v" PUSU_VERSION "-linux; latest " << release.tag << '\n'
                    << (release.version > pusu::current_release_version() ? "Update available" : "No newer stable update") << '\n'
                    << release.url << '\n' << release.size << " bytes SHA256 " << release.sha256 << '\n';
                return 0;
            }
            if (argument != "--data" && argument != "--settings") throw std::runtime_error("Unknown launcher argument: " + argument);
            if (++i >= argc || !*argv[i]) throw std::runtime_error("Missing value for " + argument);
            if (argument == "--data") { ui.data = argv[i]; data_set = true; }
            else { ui.settings_path = argv[i]; settings_set = true; }
        }
        if (!data_set) ui.data = pusu::user_data_directory() / "data";
        if (!settings_set) ui.settings_path = pusu::user_settings_file();
        ui.data = fs::absolute(ui.data);
        ui.settings_path = fs::absolute(ui.settings_path);
        ui.executable = pusu::executable_directory() / "pusu-game";
        return graphical_launcher(ui);
    } catch (const std::exception& error) {
        std::cerr << "pusu-launcher: " << error.what() << '\n';
        if (gdk_display_get_default()) {
            auto* dialog = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
                GTK_BUTTONS_CLOSE, "%s", error.what());
            gtk_dialog_run(GTK_DIALOG(dialog));
            gtk_widget_destroy(dialog);
        }
        return 1;
    }
}
