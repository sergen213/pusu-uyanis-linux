#pragma once

#include "setup_art.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pusu {

// Uncompressed true-colour TGA (the original interface and font textures) and baseline/progressive JPEG
// (the original loading screens), decoded without GTK image loaders. Failures return null.
Surface load_tga_surface(const std::filesystem::path& path);
Surface load_jpeg_surface(const std::filesystem::path& path);

// One original menu font: a white glyph atlas plus font/*.fnt metrics (line height, then cp1254 code,
// x, y and width per glyph). Glyphs are copied into their own padded surfaces so scaling never samples
// a neighbour.
class BitmapFont {
public:
    bool load(const std::filesystem::path& metrics, const std::filesystem::path& atlas);
    explicit operator bool() const { return height_ > 0; }
    bool covers(std::string_view utf8) const;
    double width(std::string_view utf8, double px) const;
    // Fill the glyph shapes with the current cairo source, top-left at (x, y), `px` tall.
    void draw(cairo_t* cr, std::string_view utf8, double x, double y, double px) const;

private:
    struct Glyph { Surface surface; int width{}; };
    std::unordered_map<char32_t, Glyph> glyphs_;
    int height_{};
};

// Runtime art for the launcher. Everything except the packaged logo and illustration comes from the
// player's own imported game data, preferring the restored Enhanced UI pack when it is installed.
struct LauncherArt {
    Surface backdrop, logo;
    cairo_rectangle_int_t backdrop_band{}, logo_band{};
    BitmapFont heading, subheading;
    std::array<Surface, 3> thumbnails;
    std::array<cairo_rectangle_int_t, 3> thumbnail_bands{};
    static LauncherArt load(const std::filesystem::path& data, const std::filesystem::path& share);
};

} // namespace pusu
