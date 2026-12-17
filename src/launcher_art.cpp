#include "launcher_art.hpp"

#include <csetjmp>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include <jpeglib.h>

namespace pusu {
namespace fs = std::filesystem;

namespace {
constexpr std::size_t max_pixels = 8192u * 8192u;

bool readable(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

std::vector<std::uint8_t> read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Windows-1254 byte (as stored, possibly sign-extended, in the .fnt files) to Unicode.
char32_t cp1254(int code) {
    const auto byte = static_cast<unsigned>(code) & 255u;
    switch (byte) {
    case 0xD0: return U'Ğ';
    case 0xDD: return U'İ';
    case 0xDE: return U'Ş';
    case 0xF0: return U'ğ';
    case 0xFD: return U'ı';
    case 0xFE: return U'ş';
    default: return byte < 0x80 || byte >= 0xA0 ? char32_t(byte) : 0;
    }
}

std::u32string decode(std::string_view utf8) {
    std::u32string out;
    const char* text = utf8.data();
    const char* stop = text + utf8.size();
    while (text < stop) {
        const gunichar c = g_utf8_get_char_validated(text, stop - text);
        if (c == gunichar(-1) || c == gunichar(-2)) return {};
        out.push_back(c);
        text = g_utf8_next_char(text);
    }
    return out;
}

struct JpegError { jpeg_error_mgr manager; std::jmp_buf jump; };
} // namespace

Surface load_tga_surface(const fs::path& path) {
    if (!readable(path)) return {};
    const auto bytes = read_file(path);
    if (bytes.size() < 18) return {};
    const int id = bytes[0], colour_map = bytes[1], type = bytes[2];
    const int width = bytes[12] | bytes[13] << 8, height = bytes[14] | bytes[15] << 8;
    const int bpp = bytes[16], descriptor = bytes[17];
    if (colour_map || type != 2 || (bpp != 24 && bpp != 32) || width < 1 || height < 1 ||
        std::size_t(width) * height > max_pixels)
        return {};
    const std::size_t channels = bpp / 8, offset = 18 + id;
    if (bytes.size() < offset + std::size_t(width) * height * channels) return {};
    Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
    if (cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS) return {};
    auto* data = cairo_image_surface_get_data(surface.get());
    const int stride = cairo_image_surface_get_stride(surface.get());
    const bool top_down = descriptor & 0x20;
    for (int y = 0; y < height; ++y) {
        const auto* source = bytes.data() + offset + std::size_t(top_down ? y : height - 1 - y) * width * channels;
        auto* row = reinterpret_cast<std::uint32_t*>(data + std::size_t(y) * stride);
        for (int x = 0; x < width; ++x, source += channels) {
            const std::uint32_t a = channels == 4 ? source[3] : 255;
            const std::uint32_t r = source[2] * a / 255, g = source[1] * a / 255, b = source[0] * a / 255;
            row[x] = a << 24 | r << 16 | g << 8 | b;
        }
    }
    cairo_surface_mark_dirty(surface.get());
    return surface;
}

Surface load_jpeg_surface(const fs::path& path) {
    if (!readable(path)) return {};
    const auto bytes = read_file(path);
    if (bytes.empty()) return {};
    jpeg_decompress_struct info{};
    JpegError error{};
    info.err = jpeg_std_error(&error.manager);
    error.manager.error_exit = [](j_common_ptr common) {
        std::longjmp(reinterpret_cast<JpegError*>(common->err)->jump, 1);
    };
    error.manager.output_message = [](j_common_ptr) {};
    cairo_surface_t* volatile target = nullptr;  // survives longjmp from libjpeg's error handler
    if (setjmp(error.jump)) {
        jpeg_destroy_decompress(&info);
        if (target) cairo_surface_destroy(target);
        return {};
    }
    jpeg_create_decompress(&info);
    jpeg_mem_src(&info, bytes.data(), static_cast<unsigned long>(bytes.size()));
    jpeg_read_header(&info, TRUE);
    info.out_color_space = JCS_EXT_BGRX;
    jpeg_start_decompress(&info);
    if (info.output_width < 1 || info.output_height < 1 || std::size_t(info.output_width) * info.output_height > max_pixels) {
        jpeg_destroy_decompress(&info);
        return {};
    }
    target = cairo_image_surface_create(CAIRO_FORMAT_RGB24, int(info.output_width), int(info.output_height));
    if (cairo_surface_status(target) != CAIRO_STATUS_SUCCESS) {
        jpeg_destroy_decompress(&info);
        cairo_surface_destroy(target);
        return {};
    }
    auto* data = cairo_image_surface_get_data(target);
    const int stride = cairo_image_surface_get_stride(target);
    while (info.output_scanline < info.output_height) {
        JSAMPROW row = data + std::size_t(info.output_scanline) * stride;
        jpeg_read_scanlines(&info, &row, 1);
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    cairo_surface_mark_dirty(target);
    return Surface(target);
}

bool BitmapFont::load(const fs::path& metrics, const fs::path& atlas_path) {
    glyphs_.clear();
    height_ = 0;
    if (!readable(metrics)) return false;
    auto atlas = load_tga_surface(atlas_path);
    if (!atlas) return false;
    std::ifstream input(metrics);
    int height = 0;
    if (!(input >> height) || height < 1) return false;
    const int atlas_width = cairo_image_surface_get_width(atlas.get());
    const int atlas_height = cairo_image_surface_get_height(atlas.get());
    int code = 0, x = 0, y = 0, width = 0;
    while (input >> code >> x >> y >> width) {
        const char32_t c = cp1254(code);
        if (!c || width < 1 || x < 0 || y < 0 || x + width > atlas_width || y + height > atlas_height) continue;
        // One transparent pixel on every side keeps filtered scaling inside this glyph.
        Surface glyph(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width + 2, height + 2));
        auto* cr = cairo_create(glyph.get());
        cairo_set_source_surface(cr, atlas.get(), 1 - x, 1 - y);
        cairo_rectangle(cr, 1, 1, width, height);
        cairo_fill(cr);
        cairo_destroy(cr);
        glyphs_[c] = Glyph{std::move(glyph), width};
    }
    if (glyphs_.empty()) return false;
    height_ = height;
    return true;
}

bool BitmapFont::covers(std::string_view utf8) const {
    const auto text = decode(utf8);
    if (!height_ || text.empty()) return false;
    for (const char32_t c : text) if (!glyphs_.contains(c)) return false;
    return true;
}

double BitmapFont::width(std::string_view utf8, double px) const {
    if (!height_) return 0;
    double total = 0;
    for (const char32_t c : decode(utf8))
        if (const auto found = glyphs_.find(c); found != glyphs_.end()) total += found->second.width;
    return total * px / height_;
}

void BitmapFont::draw(cairo_t* cr, std::string_view utf8, double x, double y, double px) const {
    if (!height_) return;
    const double scale = px / height_;
    for (const char32_t c : decode(utf8)) {
        const auto found = glyphs_.find(c);
        if (found == glyphs_.end()) continue;
        cairo_save(cr);
        cairo_translate(cr, x, y);
        cairo_scale(cr, scale, scale);
        auto* pattern = cairo_pattern_create_for_surface(found->second.surface.get());
        cairo_matrix_t matrix;
        cairo_matrix_init_translate(&matrix, 1, 1);
        cairo_pattern_set_matrix(pattern, &matrix);
        cairo_pattern_set_filter(pattern, CAIRO_FILTER_GOOD);
        cairo_mask(cr, pattern);
        cairo_pattern_destroy(pattern);
        cairo_restore(cr);
        x += found->second.width * scale;
    }
}

LauncherArt LauncherArt::load(const fs::path& data, const fs::path& share) {
    LauncherArt art;
    const auto pack = share / "enhanced-ui";
    auto first_tga = [](std::initializer_list<fs::path> paths) {
        for (const auto& path : paths) if (auto surface = load_tga_surface(path)) return surface;
        return Surface{};
    };
    art.backdrop = first_tga({pack / "textures/3te_interface/menu_background.tga",
                              data / "textures/3te_interface/menu_background.tga"});
    if (art.backdrop) art.backdrop_band = picture_band(art.backdrop.get());
    else if ((art.backdrop = load_png_surface(share / "installer.png"))) {
        // Packaged illustration: skip its baked-in logo so the rail logo is not repeated.
        const auto band = picture_band(art.backdrop.get());
        const int skip = band.width / 3;
        art.backdrop_band = {band.x + skip, band.y, band.width - skip, band.height};
    }
    art.logo = first_tga({pack / "textures/3te_interface/menu_background_pusu.tga"});
    if (!art.logo) art.logo = load_png_surface(share / "pusu.png");
    if (!art.logo) art.logo = first_tga({data / "textures/3te_interface/menu_background_pusu.tga"});
    if (art.logo) art.logo_band = {0, 0, cairo_image_surface_get_width(art.logo.get()), cairo_image_surface_get_height(art.logo.get())};
    for (auto [font, name] : {std::pair{&art.heading, "menu_ana_baslik"}, std::pair{&art.subheading, "menu_alt_baslik"}}) {
        const std::string fnt = std::string(name) + ".fnt", tga = std::string(name) + ".tga";
        if (!font->load(pack / "font" / fnt, pack / "textures/3te_text" / tga))
            font->load(data / "font" / fnt, data / "textures/3te_text" / tga);
    }
    // Full-size loading screens first; the 256-pixel load-menu shots only if those are missing.
    constexpr std::array<const char*, 3> scenes{"surlar_3", "haydarpasa_limani", "beyaz_oda"};
    constexpr std::array<const char*, 3> small{"sur_ici", "haydarpasa", "guc_santrali"};
    const auto levels = data / "textures/3te_level_load";
    for (std::size_t i = 0; i < scenes.size(); ++i) {
        art.thumbnails[i] = load_jpeg_surface(levels / scenes[i] / "pusu000.jpg");
        if (!art.thumbnails[i]) art.thumbnails[i] = load_jpeg_surface(levels / "load_menu" / (std::string(small[i]) + ".jpg"));
        if (art.thumbnails[i]) art.thumbnail_bands[i] = picture_band(art.thumbnails[i].get());
    }
    return art;
}

} // namespace pusu
