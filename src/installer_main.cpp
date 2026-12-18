#include "importer.hpp"
#include "settings.hpp"
#include "setup_art.hpp"
#include "updater.hpp"

#include <gtk/gtk.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;

void error_dialog(GtkWindow* parent, const std::string& message) {
    auto* dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", message.c_str());
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

void report_to_stderr(double fraction, std::string_view message) {
    std::cerr << static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 100) << "% " << message << '\n';
}

// Version of the installed game; nullopt for games older than --version (0.2.1 and earlier).
std::optional<pusu::ReleaseVersion> installed_version(const fs::path& root) {
    std::string game = (root / "bin/pusu-game").string();
    gchar* arguments[] = {game.data(), const_cast<gchar*>("--version"), nullptr};
    gchar *output = nullptr, *diagnostic = nullptr;
    gint status = 0;
    if (!g_spawn_sync(nullptr, arguments, nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, &output, &diagnostic, &status, nullptr))
        return std::nullopt;
    std::unique_ptr<gchar, decltype(&g_free)> owned_output(output, g_free), owned_diagnostic(diagnostic, g_free);
    if (!g_spawn_check_wait_status(status, nullptr) || !output) return std::nullopt;
    std::string_view text(output);
    constexpr std::string_view prefix = "pusu-game ";
    if (!text.starts_with(prefix)) return std::nullopt;
    text.remove_prefix(prefix.size());
    if (const auto end = text.find_first_of("\r\n"); end != text.npos) text = text.substr(0, end);
    try { return pusu::release_version("v" + std::string(text) + "-linux"); }
    catch (const std::exception&) { return std::nullopt; }
}

// Start the installed game. A newer installer (a downloaded AppImage) first brings the
// installation up to its own version: the one manual update from 0.2.1, whose built-in
// updater cannot install releases without the settings launcher.
// update_runtime with a small progress window when a display is available (it copies the
// whole installation and can take a minute).
void update_with_progress(const fs::path& root) {
    const auto runtime = pusu::executable_directory();
    if (!gtk_init_check(nullptr, nullptr)) { pusu::update_runtime(root, runtime, report_to_stderr); return; }
    struct State { std::mutex mutex; double fraction{}; std::string message{"Preparing"}; bool done{}; std::exception_ptr error; } state;
    auto* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Pusu: Uyanış — updating");
    gtk_window_set_default_size(GTK_WINDOW(window), 520, -1);
    pusu::install_setup_style(window, "");
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(box), 24);
    gtk_container_add(GTK_CONTAINER(window), box);
    auto* title = gtk_label_new("Updating your Pusu installation to " PUSU_VERSION ".\nSaved games, settings and imported game data are kept.");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    auto* bar = gtk_progress_bar_new();
    auto* status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(status), 0);
    for (auto* widget : {title, bar, status}) gtk_box_pack_start(GTK_BOX(box), widget, FALSE, FALSE, 0);
    g_signal_connect(window, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean { return TRUE; }), nullptr);
    gtk_widget_show_all(window);
    struct Widgets { State* state; GtkWidget *bar, *status; } widgets{&state, bar, status};
    const auto timer = g_timeout_add(100, +[](gpointer value) -> gboolean {
        auto& w = *static_cast<Widgets*>(value);
        std::lock_guard lock(w.state->mutex);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(w.bar), w.state->fraction);
        gtk_label_set_text(GTK_LABEL(w.status), w.state->message.c_str());
        if (w.state->done) gtk_main_quit();
        return G_SOURCE_CONTINUE;
    }, &widgets);
    std::thread worker([&] {
        try {
            pusu::update_runtime(root, runtime, [&](double fraction, std::string_view message) {
                report_to_stderr(fraction, message);
                std::lock_guard lock(state.mutex);
                state.fraction = fraction;
                state.message = message;
            });
        } catch (...) { state.error = std::current_exception(); }
        std::lock_guard lock(state.mutex);
        state.done = true;
    });
    gtk_main();
    worker.join();
    g_source_remove(timer);
    gtk_widget_destroy(window);
    while (gtk_events_pending()) gtk_main_iteration();
    if (state.error) std::rethrow_exception(state.error);
}

[[noreturn]] void open_game(const fs::path& root) {
    const auto installed = installed_version(root);
    std::vector<std::string> arguments{"--data", (root / "data").string(), "--settings", pusu::user_settings_file().string()};
    if (!installed || *installed < pusu::current_release_version()) {
        std::cerr << "Updating the installed runtime to " PUSU_VERSION "\n";
        update_with_progress(root);
        // The game says so on its main menu.
        arguments.insert(arguments.end(), {"--updated", "v" PUSU_VERSION "-linux"});
    }
    pusu::replace_process(root / "bin/pusu-game", arguments);
}

// Second half of an in-game update (docs/IN_GAME_SETTINGS.md §6). The game started this
// installer from the verified release it extracted into `workspace`; install it, remove the
// workspace and start the installed game. On failure the installation is unchanged and the
// old game starts with the reason.
int finish_update(const fs::path& root, const fs::path& data, const fs::path& settings,
                  const fs::path& workspace, const std::string& version) {
    const auto own = fs::weakly_canonical(pusu::executable_directory());
    const auto space = fs::weakly_canonical(workspace);
    if (!workspace.is_absolute() || !space.filename().string().starts_with("pusu-update-") ||
        own.lexically_relative(space).empty() || *own.lexically_relative(space).begin() == "..")
        throw std::runtime_error("--finish-update must run from its own update workspace");
    std::string failure;
    try { pusu::update_runtime(root, own, report_to_stderr); }
    catch (const std::exception& error) { failure = error.what(); }
    std::error_code ignored;
    fs::remove_all(space, ignored);
    if (failure.empty()) {
        std::cerr << "pusu-installer: installed " << version << ", starting the new game\n";
        pusu::replace_process(root / "bin/pusu-game",
            {"--data", data.string(), "--settings", settings.string(), "--updated", version});
    }
    std::cerr << "pusu-installer: update failed, starting the installed game: " << failure << '\n';
    pusu::replace_process(root / "bin/pusu-game",
        {"--data", data.string(), "--settings", settings.string(), "--update-failed", failure});
}

struct Installer {
    GtkWidget *window{}, *source{}, *destination{}, *desktop{}, *desktop_enabled{};
    GtkWidget *install{}, *launch{}, *progress{}, *status{};
    GtkWidget* input_grid{};
    std::array<GtkWidget*, 3> steps{};
    pusu::Surface art, logo;
    cairo_rectangle_int_t art_band{};
    bool busy{};
    fs::path installed_directory;
    std::mutex mutex;
    double fraction{};
    std::string message;
};

// Installer styling on top of the shared setup stylesheet: condensed heading, step strip, large actions.
constexpr const char* installer_css = R"css(
.pusu label.heading { font-family: Oswald, "Bebas Neue", "Fira Sans Condensed", "Roboto Condensed",
  "Liberation Sans Narrow", "DejaVu Sans Condensed", sans-serif; font-weight: 800; font-size: 25pt; color: #f2f2f2; }
.pusu .step label { color: #8c8c8e; font-weight: bold; }
.pusu .step label.step-badge { background-color: rgba(72, 72, 76, 0.95); color: #d2d2d4; border-radius: 12px;
  min-width: 24px; min-height: 24px; }
.pusu .step.current label { color: #f2f2f2; }
.pusu .step.current label.step-badge { background-color: @pusu_blood; color: #ffffff; }
.pusu .step.done label.step-badge { background-color: rgba(142, 0, 0, 0.45); color: #f0f0f0; }
.pusu .step-line { background-color: rgba(130, 130, 134, 0.6); min-height: 2px; min-width: 26px; }
.pusu .field-label { font-weight: bold; margin-top: 6px; }
.pusu button.action { min-height: 46px; min-width: 170px; font-size: 12.5pt; font-weight: bold; }
.pusu label.status { color: #d0d0d2; }
)css";

// Label above its entry; the entry's browse button sits to its right on the same line.
GtkWidget* labelled_entry(GtkWidget* grid, int row, const char* label_text) {
    auto* label = gtk_label_new_with_mnemonic(label_text);
    auto* entry = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(label), "field-label");
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), label, 0, row, 2, 1);
    gtk_grid_attach(GTK_GRID(grid), entry, 0, row + 1, 1, 1);
    return entry;
}

// Step strip: Choose media → Import → Play, following the installer's existing states only.
void set_step(Installer& ui, std::size_t current) {
    for (std::size_t i = 0; i < ui.steps.size(); ++i) {
        auto* style = gtk_widget_get_style_context(ui.steps[i]);
        gtk_style_context_remove_class(style, "current");
        gtk_style_context_remove_class(style, "done");
        if (i < current) gtk_style_context_add_class(style, "done");
        else if (i == current) gtk_style_context_add_class(style, "current");
    }
}

gboolean draw_installer_backdrop(GtkWidget* widget, cairo_t* cr, gpointer value) {
    const auto& ui = *static_cast<Installer*>(value);
    const double w = gtk_widget_get_allocated_width(widget), h = gtk_widget_get_allocated_height(widget);
    cairo_set_source_rgb(cr, .05, .05, .055);
    cairo_paint(cr);
    // The packaged menu illustration (hall and logo) fills the window, anchored at the logo side.
    if (ui.art) pusu::paint_cover(cr, ui.art.get(), ui.art_band, 0, 0, w, h, 0);
    else if (ui.logo) pusu::paint_cover(cr, ui.logo.get(), {0, 0, cairo_image_surface_get_width(ui.logo.get()),
        cairo_image_surface_get_height(ui.logo.get())}, 40, 40, 300, 300);
    auto* wash = cairo_pattern_create_linear(0, 0, w, 0);
    cairo_pattern_add_color_stop_rgba(wash, std::min(1.0, 360 / w), .04, .04, .045, 0);
    cairo_pattern_add_color_stop_rgba(wash, std::min(1.0, 600 / w), .04, .04, .045, .84);
    cairo_pattern_add_color_stop_rgba(wash, 1, .04, .04, .045, .88);
    cairo_set_source(cr, wash);
    cairo_paint(cr);
    cairo_pattern_destroy(wash);
    return FALSE;
}

void choose(GtkButton* button, gpointer value) {
    auto* state = static_cast<Installer*>(value);
    const bool source = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "source"));
    auto* entry = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(button), "entry"));
    auto* dialog = gtk_file_chooser_dialog_new(source ? "Select original Pusu disc image" : "Select destination folder",
        GTK_WINDOW(state->window), source ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Select", GTK_RESPONSE_ACCEPT, nullptr);
    if (source) {
        auto* filter = gtk_file_filter_new();
        gtk_file_filter_set_name(filter, "Pusu disc images (CUE, BIN, ISO)");
        gtk_file_filter_add_custom(filter, GTK_FILE_FILTER_FILENAME,
            +[](const GtkFileFilterInfo* info, gpointer) -> gboolean {
                const char* extension = info->filename ? g_strrstr(info->filename, ".") : nullptr;
                return extension && (g_ascii_strcasecmp(extension, ".cue") == 0 ||
                    g_ascii_strcasecmp(extension, ".bin") == 0 || g_ascii_strcasecmp(extension, ".iso") == 0);
            }, nullptr, nullptr);
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    }
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (path) { gtk_entry_set_text(GTK_ENTRY(entry), path); g_free(path); }
    }
    gtk_widget_destroy(dialog);
}

void browse(GtkWidget* grid, int row, GtkWidget* entry, bool source, Installer& state) {
    auto* button = gtk_button_new_with_mnemonic(source ? "_Browse image…" : "Choose _folder…");
    g_object_set_data(G_OBJECT(button), "source", GINT_TO_POINTER(source));
    g_object_set_data(G_OBJECT(button), "entry", entry);
    g_signal_connect(button, "clicked", G_CALLBACK(choose), &state);
    gtk_grid_attach(GTK_GRID(grid), button, 1, row + 1, 1, 1);
}

struct ImportJob { Installer* ui; pusu::InstallRequest request; };

void install_worker(GTask* task, gpointer, gpointer data, GCancellable*) {
    auto* job = static_cast<ImportJob*>(data);
    try {
        pusu::install_source(job->request, [ui = job->ui](double fraction, std::string_view message) {
            std::lock_guard lock(ui->mutex);
            ui->fraction = std::clamp(fraction, 0.0, 1.0);
            ui->message = message;
        });
        g_task_return_boolean(task, TRUE);
    } catch (const std::exception& error) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", error.what());
    } catch (...) {
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "Unknown installation failure");
    }
}

void install_complete(GObject*, GAsyncResult* result, gpointer data) {
    auto& ui = *static_cast<Installer*>(data);
    GError* error = nullptr;
    bool ok = g_task_propagate_boolean(G_TASK(result), &error);
    ui.busy = false;
    gtk_widget_set_sensitive(ui.input_grid, TRUE);
    gtk_widget_set_sensitive(ui.source, TRUE);
    gtk_widget_set_sensitive(ui.destination, TRUE);
    gtk_widget_set_sensitive(ui.desktop_enabled, TRUE);
    gtk_widget_set_sensitive(ui.desktop, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.desktop_enabled)));
    gtk_widget_set_sensitive(ui.install, TRUE);
    gtk_widget_set_sensitive(ui.launch, ok);
    set_step(ui, ok ? 2 : 0);
    if (ok) {
        // Playing is now the main action.
        gtk_style_context_remove_class(gtk_widget_get_style_context(ui.install), "primary");
        gtk_style_context_add_class(gtk_widget_get_style_context(ui.install), "ghost");
        gtk_style_context_remove_class(gtk_widget_get_style_context(ui.launch), "ghost");
        gtk_style_context_add_class(gtk_widget_get_style_context(ui.launch), "primary");
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(ui.progress), 1);
        gtk_label_set_text(GTK_LABEL(ui.status), "Installation complete. Play Pusu: settings are in the game's AYARLAR menu.");
        gtk_widget_grab_focus(ui.launch);
    } else {
        gtk_label_set_text(GTK_LABEL(ui.status), error->message);
        error_dialog(GTK_WINDOW(ui.window), error->message);
        g_error_free(error);
        gtk_widget_grab_focus(ui.source);
    }
}

void start_install(GtkButton*, gpointer data) {
    auto& ui = *static_cast<Installer*>(data);
    try {
        pusu::InstallRequest request;
        request.source = gtk_entry_get_text(GTK_ENTRY(ui.source));
        request.destination = gtk_entry_get_text(GTK_ENTRY(ui.destination));
        request.runtime_directory = pusu::executable_directory();
        request.applications_directory = pusu::user_data_directory().parent_path() / "applications";
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.desktop_enabled)))
            request.desktop_directory = gtk_entry_get_text(GTK_ENTRY(ui.desktop));
        if (request.source.empty() || request.destination.empty())
            throw std::runtime_error("Select the original disc image and an installation destination.");
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui.desktop_enabled)) && request.desktop_directory.empty())
            throw std::runtime_error("Choose a desktop shortcut directory, or disable the desktop shortcut.");
        ui.installed_directory = fs::absolute(request.destination).lexically_normal();
        ui.busy = true;
        set_step(ui, 1);
        gtk_widget_set_sensitive(ui.input_grid, FALSE);
        for (auto* widget : {ui.source, ui.destination, ui.desktop_enabled, ui.desktop, ui.install, ui.launch})
            gtk_widget_set_sensitive(widget, FALSE);
        {
            std::lock_guard lock(ui.mutex);
            ui.fraction = 0;
            ui.message = "Reading original installation media…";
        }
        auto* task = g_task_new(nullptr, nullptr, install_complete, &ui);
        g_task_set_task_data(task, new ImportJob{&ui, std::move(request)},
            [](gpointer job) { delete static_cast<ImportJob*>(job); });
        g_task_run_in_thread(task, install_worker);
        g_object_unref(task);
    } catch (const std::exception& error) { error_dialog(GTK_WINDOW(ui.window), error.what()); }
}

int graphical_install(const std::string& launch_error = {}) {
    const auto schemas = pusu::executable_directory() / "../share/glib-2.0/schemas";
    if (fs::is_directory(schemas)) g_setenv("GSETTINGS_SCHEMA_DIR", schemas.c_str(), TRUE);
    const auto thai_dictdir = pusu::executable_directory() / "../share/libthai";
    if (fs::is_regular_file(thai_dictdir / "thbrk.tri")) g_setenv("LIBTHAI_DICTDIR", thai_dictdir.c_str(), TRUE);
    if (!gtk_init_check(nullptr, nullptr)) throw std::runtime_error("Cannot open a graphical display. Use --install or --extract-only for command-line installation.");
    Installer ui;
    ui.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(ui.window), "Pusu — Native Linux Installation");
    gtk_window_set_default_size(GTK_WINDOW(ui.window), 1100, 680);
    pusu::install_setup_style(ui.window, installer_css);
    const auto share = pusu::executable_directory() / "../share/pusu";
    if ((ui.art = pusu::load_png_surface(share / "installer.png"))) ui.art_band = pusu::picture_band(ui.art.get());
    else ui.logo = pusu::load_png_surface(share / "pusu.png");
    auto* root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_container_add(GTK_CONTAINER(ui.window), root);
    g_signal_connect(root, "draw", G_CALLBACK(draw_installer_backdrop), &ui);
    auto* artwork = gtk_drawing_area_new();
    gtk_widget_set_size_request(artwork, 430, -1);
    atk_object_set_name(gtk_widget_get_accessible(artwork), "Original Pusu game artwork");
    gtk_box_pack_start(GTK_BOX(root), artwork, FALSE, FALSE, 0);
    auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(box, 34);
    gtk_widget_set_margin_bottom(box, 28);
    gtk_widget_set_margin_start(box, 40);
    gtk_widget_set_margin_end(box, 40);
    gtk_box_pack_start(GTK_BOX(root), box, TRUE, TRUE, 0);
    auto* heading = gtk_label_new("NATIVE LINUX INSTALLATION");
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "heading");
    gtk_label_set_xalign(GTK_LABEL(heading), 0);
    gtk_box_pack_start(GTK_BOX(box), heading, FALSE, FALSE, 0);
    auto* steps = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    const std::array<const char*, 3> step_names{"Choose media", "Import", "Play"};
    for (std::size_t i = 0; i < step_names.size(); ++i) {
        if (i) {
            auto* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            gtk_style_context_add_class(gtk_widget_get_style_context(line), "step-line");
            gtk_widget_set_valign(line, GTK_ALIGN_CENTER);
            gtk_box_pack_start(GTK_BOX(steps), line, FALSE, FALSE, 0);
        }
        auto* step = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_style_context_add_class(gtk_widget_get_style_context(step), "step");
        auto* badge = gtk_label_new(std::to_string(i + 1).c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(badge), "step-badge");
        gtk_box_pack_start(GTK_BOX(step), badge, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(step), gtk_label_new(step_names[i]), FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(steps), step, FALSE, FALSE, 0);
        ui.steps[i] = step;
    }
    set_step(ui, 0);
    gtk_box_pack_start(GTK_BOX(box), steps, FALSE, FALSE, 4);
    auto* instructions = gtk_label_new("Import only original Pusu media you own. This independent native Linux implementation imports assets locally and runs no Windows programs. Original artwork and assets retain their owners' rights; importing does not accept or change any licence terms.");
    gtk_style_context_add_class(gtk_widget_get_style_context(instructions), "dim");
    gtk_label_set_line_wrap(GTK_LABEL(instructions), TRUE);
    gtk_label_set_xalign(GTK_LABEL(instructions), 0);
    gtk_box_pack_start(GTK_BOX(box), instructions, FALSE, FALSE, 0);
    auto* grid = gtk_grid_new();
    ui.input_grid = grid;
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 4);
    ui.source = labelled_entry(grid, 0, "Disc _image:");
    browse(grid, 0, ui.source, true, ui);
    ui.destination = labelled_entry(grid, 2, "_Installation folder:");
    gtk_entry_set_text(GTK_ENTRY(ui.destination), pusu::user_data_directory().c_str());
    browse(grid, 2, ui.destination, false, ui);
    ui.desktop_enabled = gtk_check_button_new_with_mnemonic("Create a desktop _shortcut (in addition to the applications menu)");
    gtk_widget_set_margin_top(ui.desktop_enabled, 8);
    gtk_grid_attach(GTK_GRID(grid), ui.desktop_enabled, 0, 4, 2, 1);
    ui.desktop = labelled_entry(grid, 5, "_Desktop folder:");
    if (const char* desktop = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP)) gtk_entry_set_text(GTK_ENTRY(ui.desktop), desktop);
    gtk_widget_set_sensitive(ui.desktop, FALSE);
    browse(grid, 5, ui.desktop, false, ui);
    g_signal_connect(ui.desktop_enabled, "toggled", G_CALLBACK(+[](GtkToggleButton* button, gpointer value) {
        auto& state = *static_cast<Installer*>(value);
        gtk_widget_set_sensitive(state.desktop, !state.busy && gtk_toggle_button_get_active(button));
    }), &ui);
    ui.progress = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(ui.progress), TRUE);
    atk_object_set_name(gtk_widget_get_accessible(ui.progress), "Installation progress");
    gtk_widget_set_margin_top(ui.progress, 10);
    gtk_box_pack_start(GTK_BOX(box), ui.progress, FALSE, FALSE, 0);
    ui.status = gtk_label_new("Choose an image and destination, then select Install.");
    gtk_style_context_add_class(gtk_widget_get_style_context(ui.status), "status");
    gtk_label_set_line_wrap(GTK_LABEL(ui.status), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(ui.status), 85);
    gtk_label_set_selectable(GTK_LABEL(ui.status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(ui.status), 0);
    gtk_box_pack_start(GTK_BOX(box), ui.status, FALSE, FALSE, 0);
    auto* buttons = gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout(GTK_BUTTON_BOX(buttons), GTK_BUTTONBOX_END);
    gtk_box_set_spacing(GTK_BOX(buttons), 14);
    ui.install = gtk_button_new_with_mnemonic("_Install");
    gtk_widget_set_can_default(ui.install, TRUE);
    gtk_window_set_default(GTK_WINDOW(ui.window), ui.install);
    ui.launch = gtk_button_new_with_mnemonic("_Play Pusu");
    gtk_widget_set_sensitive(ui.launch, FALSE);
    for (auto [button, role] : {std::pair{ui.install, "primary"}, std::pair{ui.launch, "ghost"}}) {
        gtk_style_context_add_class(gtk_widget_get_style_context(button), "action");
        gtk_style_context_add_class(gtk_widget_get_style_context(button), role);
    }
    gtk_container_add(GTK_CONTAINER(buttons), ui.install);
    gtk_container_add(GTK_CONTAINER(buttons), ui.launch);
    gtk_box_pack_end(GTK_BOX(box), buttons, FALSE, FALSE, 0);
    g_signal_connect(ui.install, "clicked", G_CALLBACK(start_install), &ui);
    g_signal_connect(ui.launch, "clicked", G_CALLBACK(+[](GtkButton*, gpointer value) {
        auto& state = *static_cast<Installer*>(value);
        try { open_game(state.installed_directory); }
        catch (const std::exception& error) { error_dialog(GTK_WINDOW(state.window), error.what()); }
    }), &ui);
    g_signal_connect(ui.window, "delete-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer value) -> gboolean {
        auto& state = *static_cast<Installer*>(value);
        if (state.busy) {
            error_dialog(GTK_WINDOW(state.window), "Installation is in progress. Wait for it to finish before closing this window.");
            return TRUE;
        }
        return FALSE;
    }), &ui);
    g_signal_connect(ui.window, "key-press-event", G_CALLBACK(+[](GtkWidget* window, GdkEventKey* event, gpointer) -> gboolean {
        if (event->keyval == GDK_KEY_Escape) { gtk_window_close(GTK_WINDOW(window)); return TRUE; }
        return FALSE;
    }), nullptr);
    g_signal_connect(ui.window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer) { gtk_main_quit(); }), nullptr);
    guint timer = g_timeout_add(100, +[](gpointer value) -> gboolean {
        auto& state = *static_cast<Installer*>(value);
        if (state.busy) {
            std::lock_guard lock(state.mutex);
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state.progress), state.fraction);
            gtk_label_set_text(GTK_LABEL(state.status), state.message.c_str());
        }
        return G_SOURCE_CONTINUE;
    }, &ui);
    gtk_widget_show_all(ui.window);
    gtk_widget_grab_focus(ui.source);
    if (!launch_error.empty()) error_dialog(GTK_WINDOW(ui.window), launch_error);
    gtk_main();
    g_source_remove(timer);
    return 0;
}

void usage() {
    std::cout << "Pusu native installer\n"
        "  pusu-installer                         start the installed game (updating it first if this\n"
        "                                         installer is newer), otherwise setup\n"
        "  pusu-installer --setup                 always open graphical setup\n"
        "  pusu-installer --extract-only SOURCE --destination DIR\n"
        "  pusu-installer --install --cue SOURCE --destination DIR --applications-dir DIR [--desktop-dir DIR]\n"
        "SOURCE may be a CUE, BIN, or ISO image. Command-line modes require explicit destinations.\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) {
            const auto root = pusu::find_installation();
            if (root.empty()) return graphical_install();
            try { open_game(root); }
            catch (const std::exception& error) {
                std::cerr << "pusu-installer: " << error.what() << '\n';
                return graphical_install(error.what());
            }
        }
        if (argc == 2 && std::string_view(argv[1]) == "--setup") return graphical_install();
        if (argc == 12 && std::string_view(argv[1]) == "--finish-update") {
            fs::path root, data, settings, workspace;
            std::string version;
            for (int i = 2; i + 1 < argc; i += 2) {
                const std::string_view option = argv[i];
                if (option == "--destination") root = argv[i + 1];
                else if (option == "--data") data = argv[i + 1];
                else if (option == "--settings") settings = argv[i + 1];
                else if (option == "--workspace") workspace = argv[i + 1];
                else if (option == "--version") version = argv[i + 1];
                else throw std::runtime_error("Unknown --finish-update option: " + std::string(option));
            }
            if (root.empty() || data.empty() || settings.empty() || workspace.empty() || version.empty())
                throw std::runtime_error("--finish-update needs --destination, --data, --settings, --workspace and --version");
            return finish_update(root, data, settings, workspace, version);
        }
        pusu::InstallRequest request;
        bool extract = false, install = false;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            auto value = [&]() -> fs::path {
                if (++i >= argc || !*argv[i]) throw std::runtime_error("Missing value for " + argument);
                return argv[i];
            };
            if (argument == "--help") { usage(); return 0; }
            if (argument == "--extract-only") { extract = true; request.source = value(); }
            else if (argument == "--install") install = true;
            else if (argument == "--cue") request.source = value();
            else if (argument == "--destination") request.destination = value();
            else if (argument == "--applications-dir") request.applications_directory = value();
            else if (argument == "--desktop-dir") request.desktop_directory = value();
            else throw std::runtime_error("Unknown argument: " + argument);
        }
        if (extract == install || request.source.empty() || request.destination.empty())
            throw std::runtime_error("Specify exactly one of --extract-only SOURCE or --install --cue SOURCE, and --destination DIR.");
        if (install && request.applications_directory.empty()) throw std::runtime_error("--install requires --applications-dir DIR.");
        if (extract && (!request.applications_directory.empty() || !request.desktop_directory.empty()))
            throw std::runtime_error("Shortcut directories apply only to --install.");
        auto progress = [](double fraction, std::string_view message) {
            std::cerr << static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 100) << "% " << message << '\n';
        };
        if (extract) pusu::extract_source(request.source, request.destination, progress);
        else {
            request.runtime_directory = pusu::executable_directory();
            pusu::install_source(request, progress);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "pusu-installer: " << error.what() << '\n';
        if (gdk_display_get_default()) error_dialog(nullptr, error.what());
        return 1;
    }
}
