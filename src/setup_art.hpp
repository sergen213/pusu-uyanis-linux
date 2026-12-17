#pragma once

#include <gtk/gtk.h>
#include <cairo.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace pusu {

struct SurfaceDeleter { void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); } };
using Surface = std::unique_ptr<cairo_surface_t, SurfaceDeleter>;

// Packaged original artwork, decoded by cairo's own libpng reader (no external GTK image-loader process).
// Missing or unreadable artwork yields null so the interface can fall back to plain colours.
inline Surface load_png_surface(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return {};
    Surface surface(cairo_image_surface_create_from_png(path.c_str()));
    if (cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS) return {};
    return surface;
}

// The original menu textures carry black letterbox bars; return the rows that hold the picture.
inline cairo_rectangle_int_t picture_band(cairo_surface_t* surface) {
    const int width = cairo_image_surface_get_width(surface), height = cairo_image_surface_get_height(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    cairo_surface_flush(surface);
    const auto* data = cairo_image_surface_get_data(surface);
    auto lit = [&](int row) {
        const auto* line = reinterpret_cast<const std::uint32_t*>(data + std::size_t(row) * stride);
        int bright = 0;
        for (int x = 0; x < width; x += 4) {
            const auto p = line[x];
            if (((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255) > 3 * 14) ++bright;
        }
        return bright * 2 > (width + 3) / 4;  // more than half of the sampled pixels
    };
    int top = 0, bottom = height;
    while (top < height - 1 && !lit(top)) ++top;
    while (bottom > top + 1 && !lit(bottom - 1)) --bottom;
    return {0, top, width, bottom - top};
}

// Paint `band` of `surface` to fill a w×h area, cropping the overflow. anchor_x picks the visible slice.
inline void paint_cover(cairo_t* cr, cairo_surface_t* surface, const cairo_rectangle_int_t& band,
                        double x, double y, double w, double h, double anchor_x = .5, double anchor_y = .5) {
    if (!surface || band.width < 1 || band.height < 1 || w <= 0 || h <= 0) return;
    const double scale = std::max(w / band.width, h / band.height);
    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    cairo_translate(cr, x - (band.width * scale - w) * anchor_x, y - (band.height * scale - h) * anchor_y);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, surface, -band.x, -band.y);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint(cr);
    cairo_restore(cr);
}

inline void rounded_rectangle(cairo_t* cr, double x, double y, double w, double h, double r) {
    r = std::min({r, w / 2, h / 2});
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

// Colours and widget styling shared by the installer and the launcher, taken from the original menus:
// paper-grey hall, near-black ink, translucent dark settings panels and the logo's blood red.
inline constexpr const char* setup_css = R"css(
@define-color pusu_blood #8e0000;
@define-color pusu_blood_hover #a80f0f;
@define-color pusu_text #ececec;
@define-color pusu_text_dim #b4b4b6;
@define-color pusu_field rgba(8, 8, 10, 0.86);
window.pusu, window.pusu.background { background-color: #0c0c0e; color: @pusu_text; }
.pusu label { color: @pusu_text; }
.pusu .dim { color: @pusu_text_dim; }
.pusu, .pusu label, .pusu entry, .pusu spinbutton, .pusu button, .pusu combobox {
  font-family: "Liberation Sans", Arimo, Arial, Helvetica, sans-serif; font-size: 10.5pt; }
.pusu .panel { background-color: rgba(30, 30, 32, 0.86); border-radius: 16px; padding: 22px 28px; }
.pusu .row { background-color: rgba(10, 10, 12, 0.42); border-radius: 7px; padding: 4px 8px 4px 16px; min-height: 34px; }
.pusu .row:hover { background-color: rgba(10, 10, 12, 0.62); }
.pusu .row-label { font-weight: bold; }
.pusu entry, .pusu spinbutton, .pusu spinbutton entry, .pusu combobox button.combo {
  background-image: none; background-color: @pusu_field; color: @pusu_text; border: 1px solid rgba(255, 255, 255, 0.10);
  border-radius: 6px; box-shadow: none; min-height: 26px; }
.pusu spinbutton entry { border: none; background-color: transparent; }
.pusu spinbutton button { background-image: none; background-color: transparent; color: @pusu_text_dim; border: none; box-shadow: none; }
.pusu spinbutton button:hover { color: @pusu_text; background-color: rgba(255, 255, 255, 0.08); }
.pusu entry:focus, .pusu spinbutton:focus, .pusu combobox button.combo:focus { border-color: @pusu_blood_hover; box-shadow: 0 0 0 1px @pusu_blood_hover; }
.pusu entry:disabled, .pusu spinbutton:disabled, .pusu combobox button.combo:disabled { color: rgba(236, 236, 236, 0.38); background-color: rgba(8, 8, 10, 0.45); }
.pusu combobox button.combo arrow { color: @pusu_text_dim; }
.pusu button { background-image: none; background-color: rgba(70, 70, 74, 0.92); color: @pusu_text; border: 1px solid rgba(255, 255, 255, 0.10);
  border-radius: 7px; box-shadow: none; text-shadow: none; padding: 5px 14px; }
.pusu button:hover { background-color: rgba(92, 92, 96, 0.95); }
.pusu button:focus { outline: 2px solid @pusu_blood_hover; outline-offset: 1px; }
.pusu button:disabled { color: rgba(236, 236, 236, 0.38); background-color: rgba(60, 60, 64, 0.45); }
.pusu button label { color: inherit; }
.pusu button.primary { background-color: @pusu_blood; border-color: @pusu_blood; color: #ffffff; border-radius: 10px; }
.pusu button.primary:hover { background-color: @pusu_blood_hover; }
.pusu button.primary:focus { outline-color: #ffffff; }
.pusu button.primary:disabled { background-color: rgba(142, 0, 0, 0.32); border-color: transparent; color: rgba(255, 255, 255, 0.40); }
.pusu button.ghost { background-color: rgba(0, 0, 0, 0.18); border: 2px solid rgba(214, 214, 214, 0.85); color: #e4e4e4; border-radius: 9px; }
.pusu button.ghost:hover { background-color: rgba(255, 255, 255, 0.08); }
.pusu button.ghost:disabled { border-color: rgba(214, 214, 214, 0.28); color: rgba(228, 228, 228, 0.36); }
.pusu check { background-image: none; background-color: @pusu_field; border: 1px solid rgba(255, 255, 255, 0.28);
  border-radius: 4px; min-width: 18px; min-height: 18px; color: transparent; -gtk-icon-shadow: none; }
.pusu check:checked { background-color: @pusu_blood; border-color: @pusu_blood_hover; color: #ffffff; }
.pusu check:hover { border-color: rgba(255, 255, 255, 0.55); }
.pusu check:disabled { background-color: rgba(8, 8, 10, 0.35); border-color: rgba(255, 255, 255, 0.12); }
.pusu check:checked:disabled { background-color: rgba(142, 0, 0, 0.35); color: rgba(255, 255, 255, 0.45); }
.pusu checkbutton:focus check { box-shadow: 0 0 0 2px @pusu_blood_hover; }
.pusu checkbutton label { color: @pusu_text; }
.pusu progressbar trough { background-image: none; background-color: rgba(255, 255, 255, 0.10); border: 1px solid rgba(255, 255, 255, 0.10); border-radius: 7px; min-height: 12px; }
.pusu progressbar progress { background-image: none; background-color: @pusu_blood; border: none; border-radius: 7px; min-height: 12px; }
.pusu progressbar text { color: @pusu_text_dim; font-size: 9pt; }
.pusu scrollbar { background-color: transparent; border: none; }
.pusu scrollbar slider { background-color: rgba(200, 200, 200, 0.35); border: none; border-radius: 6px; min-width: 6px; }
.pusu scrollbar slider:hover { background-color: rgba(220, 220, 220, 0.6); }
.pusu scrolledwindow, .pusu viewport { background-color: transparent; border: none; }
.pusu menu, .pusu .menu, .pusu combobox window menu { background-color: #1c1c1e; color: @pusu_text; border: 1px solid rgba(255, 255, 255, 0.12); }
.pusu menu menuitem { color: @pusu_text; padding: 6px 12px; }
.pusu menu menuitem:hover { background-color: @pusu_blood; color: #ffffff; }
.pusu menu menuitem label { color: inherit; }
.pusu selection, .pusu label selection { background-color: @pusu_blood; color: #ffffff; }
tooltip.background { background-color: rgba(16, 16, 18, 0.96); border: 1px solid rgba(255, 255, 255, 0.14); border-radius: 6px; }
tooltip label { color: #ececec; }
)css";

// Install the shared stylesheet plus the program's own rules above the user's GTK theme.
inline void install_setup_style(GtkWidget* window, const char* program_css) {
    auto* provider = gtk_css_provider_new();
    std::string css = setup_css;
    css += program_css;
    gtk_css_provider_load_from_data(provider, css.c_str(), -1, nullptr);
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(window), GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    gtk_style_context_add_class(gtk_widget_get_style_context(window), "pusu");
}

} // namespace pusu
