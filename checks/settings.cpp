#include "settings.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

int main() {
    char pattern[] = "/tmp/pusu-settings-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    assert(directory);
    const std::filesystem::path root(directory), file = root / "config/settings.ini";
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(root, error); }
    } cleanup{root};
    auto rejects = [](auto operation) {
        bool rejected = false;
        try { operation(); } catch (const std::runtime_error&) { rejected = true; }
        assert(rejected);
    };
    const auto missing = pusu::read_settings(file);
    assert(missing.renderer == "opengl");
    assert(missing.render_scale == 100);
    assert(!missing.fsr_upscale && !missing.fsr_frame_generation);
    assert(missing.fsr_quality=="custom");
    assert(!missing.restore_opening_dialogue);
    assert(missing.water_quality == 1);
    assert(!missing.enhanced_ui);
    assert(!missing.buffer_use);
    assert(missing.ray_caster_shadows && missing.ray_dynamic_lights && missing.lighting_bounce == 1.0f);
    assert(missing.ragdolls);
    auto expected = missing;
    expected.ragdolls = false;
    expected.restore_opening_dialogue = true;
    expected.enhanced_ui = true;
    expected.buffer_use = true;
    expected.renderer = "vulkan";
    expected.width = 1920; expected.height = 1080;
    expected.render_scale = 67;
    expected.display_index = 1; expected.refresh_hz = 144; expected.gamepad = false;
    expected.fullscreen = true; expected.vsync = false;
    expected.reference_fov = 105.75f; expected.mouse_sensitivity = -27.5f;
    expected.msaa = 8; expected.anisotropy = 16; expected.gamma = 1.25f;
    expected.bloom = false; expected.ray_tracing = false;
    expected.master_volume = .823456f; expected.sfx_volume = .15f; expected.music_volume = .25f;
    expected.ray_shadows = false; expected.ray_reflections = true;
    expected.ray_ao = true;
    expected.ray_gi = true;
    expected.ray_gi_second_bounce = true;
    expected.ray_gi_filter = true;
    expected.ray_contacts = true;
    expected.ray_area_lights = true;
    expected.ray_ao_filter = true;
    expected.ray_caster_shadows = false;
    expected.ray_dynamic_lights = false;
    expected.lighting_bounce = 1.625f;
    expected.temporal_upscale = true;
    expected.rt_quality = 3; expected.rt_debug = 14; expected.rt_samples = 7;
    expected.frame_rate_cap = 45;
    expected.rt_max_height = 720;
    expected.rt_radius = 37.23456f; expected.sun_angle = 1.123456f;
    expected.sky_strength = 1.8125f; expected.rt_volume = true;
    expected.auto_exposure = true; expected.adaptation_speed = .375f;
    expected.hdr_tonemapping = false; expected.exposure_ev = -3.125f;
    expected.virtual_light_enabled = true;
    expected.virtual_light_azimuth = 273.25f; expected.virtual_light_elevation = -17.5f;
    expected.virtual_light_red = .123456f; expected.virtual_light_green = .5f;
    expected.virtual_light_blue = .75f; expected.virtual_light_strength = 7.625f;
    pusu::write_settings(file, expected);
    const auto actual = pusu::read_settings(file);
    assert(actual.restore_opening_dialogue);
    assert(actual.buffer_use);
    assert(!actual.ragdolls);
    assert(actual.renderer == expected.renderer && actual.width == expected.width && actual.height == expected.height);
    assert(actual.display_index == 1 && actual.refresh_hz == 144 && !actual.gamepad);
    assert(actual.fullscreen == expected.fullscreen && actual.vsync == expected.vsync);
    assert(actual.reference_fov == expected.reference_fov && actual.mouse_sensitivity == expected.mouse_sensitivity);
    assert(actual.msaa == expected.msaa && actual.anisotropy == expected.anisotropy && actual.gamma == expected.gamma);
    assert(actual.bloom == expected.bloom && actual.ray_tracing == expected.ray_tracing);
    assert(actual.master_volume == expected.master_volume && actual.sfx_volume == expected.sfx_volume && actual.music_volume == expected.music_volume);
    auto same_enhancements = [](const pusu::Settings& a, const pusu::Settings& b) {
        assert(a.enhanced_ui == b.enhanced_ui);
        assert(a.render_scale == b.render_scale);
        assert(a.ray_shadows == b.ray_shadows && a.ray_reflections == b.ray_reflections);
        assert(a.ray_ao == b.ray_ao);
        assert(a.ray_gi == b.ray_gi);
        assert(a.ray_gi_second_bounce == b.ray_gi_second_bounce);
        assert(a.ray_gi_filter == b.ray_gi_filter);
        assert(a.ray_contacts == b.ray_contacts);
        assert(a.ray_area_lights == b.ray_area_lights);
        assert(a.ray_ao_filter == b.ray_ao_filter);
        assert(a.ray_caster_shadows == b.ray_caster_shadows && a.ray_dynamic_lights == b.ray_dynamic_lights);
        assert(a.lighting_bounce == b.lighting_bounce);
        assert(a.temporal_upscale == b.temporal_upscale);
        assert(a.rt_quality == b.rt_quality && a.rt_debug == b.rt_debug && a.rt_samples == b.rt_samples);
        assert(a.rt_max_height == b.rt_max_height);
        assert(a.rt_radius == b.rt_radius && a.sun_angle == b.sun_angle && a.sky_strength == b.sky_strength);
        assert(a.rt_volume == b.rt_volume && a.auto_exposure == b.auto_exposure);
        assert(a.adaptation_speed == b.adaptation_speed);
        assert(a.hdr_tonemapping == b.hdr_tonemapping && a.exposure_ev == b.exposure_ev);
        assert(a.virtual_light_enabled == b.virtual_light_enabled);
        assert(a.virtual_light_azimuth == b.virtual_light_azimuth && a.virtual_light_elevation == b.virtual_light_elevation);
        assert(a.virtual_light_red == b.virtual_light_red && a.virtual_light_green == b.virtual_light_green);
        assert(a.virtual_light_blue == b.virtual_light_blue && a.virtual_light_strength == b.virtual_light_strength);
    };
    same_enhancements(actual, expected);
    auto ray_preference = expected;
    ray_preference.renderer = "opengl";
    ray_preference.ray_tracing = true;
    pusu::write_settings(file, ray_preference);
    const auto opengl = pusu::read_settings(file);
    assert(opengl.renderer == "opengl" && opengl.ray_tracing);
    same_enhancements(opengl, ray_preference);
    ray_preference.renderer = "vulkan";
    pusu::write_settings(file, ray_preference);
    const auto vulkan = pusu::read_settings(file);
    assert(vulkan.renderer == "vulkan" && vulkan.ray_tracing);
    same_enhancements(vulkan, ray_preference);
    auto inverse = ray_preference;
    inverse.enhanced_ui = false;
    inverse.ray_shadows = !inverse.ray_shadows;
    inverse.ray_reflections = !inverse.ray_reflections;
    inverse.ray_ao = !inverse.ray_ao;
    inverse.ray_gi = !inverse.ray_gi;
    inverse.ray_gi_second_bounce = !inverse.ray_gi_second_bounce;
    inverse.ray_gi_filter = !inverse.ray_gi_filter;
    inverse.ray_contacts = !inverse.ray_contacts;
    inverse.ray_area_lights = !inverse.ray_area_lights;
    inverse.ray_ao_filter = !inverse.ray_ao_filter;
    inverse.ray_caster_shadows = !inverse.ray_caster_shadows;
    inverse.ray_dynamic_lights = !inverse.ray_dynamic_lights;
    inverse.temporal_upscale = !inverse.temporal_upscale;
    inverse.rt_volume = !inverse.rt_volume;
    inverse.auto_exposure = !inverse.auto_exposure;
    inverse.hdr_tonemapping = !inverse.hdr_tonemapping;
    inverse.virtual_light_enabled = !inverse.virtual_light_enabled;
    pusu::write_settings(file, inverse);
    same_enhancements(pusu::read_settings(file), inverse);
    pusu::write_settings(file, expected);
    struct stat status{};
    assert(::stat(file.c_str(), &status) == 0 && (status.st_mode & 0777) == 0600);
    for (const auto& bad : {"display_index=-2\n", "refresh_hz=-1\n", "gamepad=2\n", "buffer_use=2\n", "ragdolls=2\n", "ragdolls=on\n", "width=319\n", "height=not-a-number\n", "fullscreen=true\n", "gamma=nan\n",
                            "msaa=3\n", "anisotropy=0\n", "master_volume=1.1\n", "renderer=pretend\n",
                            "mouse_sensitivity=-100.01\n", "mouse_sensitivity=100.01\n",
                            "lighting_preset=unknown\n", "lighting_preset=original\nlighting_preset=quality\n",
                            "rt_quality=high\n", "rt_samples=1.5\n", "rt_debug=1\nrt_debug=2\n",
                            "rt_max_height=359\n", "rt_max_height=16385\n",
                            "rt_samples=0\nlighting_preset=balanced\n", "lighting_preset=ultra\nray_gi=2\n",
                            "gamma=1\ngamma=2\n", "unknown=0\n", "width\n", "music_volume=0.1 trailing\n"}) {
        { std::ofstream stream(file); stream << bad; }
        rejects([&] { (void)pusu::read_settings(file); });
    }
    // Existing GL configurations gain inactive Vulkan preferences, not a sun.
    { std::ofstream stream(file); stream << "renderer=opengl\nray_tracing=0\n"; }
    const auto legacy = pusu::read_settings(file);
    assert(legacy.display_index == -1 && legacy.refresh_hz == 0 && legacy.gamepad);
    assert(legacy.ragdolls); // Existing configurations gain the default.
    assert(legacy.renderer == "opengl" && !legacy.ray_tracing);
    assert(!legacy.enhanced_ui);
    assert(legacy.ray_shadows && legacy.ray_reflections && legacy.hdr_tonemapping && legacy.exposure_ev == 0);
    assert(!legacy.virtual_light_enabled && legacy.virtual_light_azimuth == 0 && legacy.virtual_light_elevation == 60);
    assert(legacy.virtual_light_red == 1 && legacy.virtual_light_green == 1 && legacy.virtual_light_blue == 1 && legacy.virtual_light_strength == .25f);
    assert(!legacy.ray_ao);
    assert(!legacy.ray_gi);
    assert(!legacy.ray_gi_second_bounce);
    assert(!legacy.ray_gi_filter);
    assert(!legacy.ray_contacts);
    assert(!legacy.ray_area_lights);
    assert(!legacy.ray_ao_filter);
    assert(!legacy.temporal_upscale);
    assert(!legacy.fsr_upscale && !legacy.fsr_frame_generation);
    assert(!legacy.rt_quality && !legacy.rt_debug && !legacy.auto_exposure && !legacy.rt_volume);
    assert(legacy.ray_caster_shadows && legacy.ray_dynamic_lights && legacy.lighting_bounce == 1.0f);
    { std::ofstream stream(file); stream << "renderer=vulkan\nray_tracing=1\nray_gi=1\n"; }
    const auto legacy_rt = pusu::read_settings(file);
    assert(legacy_rt.rt_quality == 0 && legacy_rt.ray_tracing && legacy_rt.ray_gi && !legacy_rt.ray_ao_filter);
    { std::ofstream stream(file); stream << "lighting_preset=original\n"; }
    const auto original = pusu::read_settings(file);
    assert(!original.ray_tracing && !original.rt_quality && original.render_scale == 100);
    assert(!original.temporal_upscale && !original.fsr_frame_generation && !original.hdr_tonemapping);
    assert(!original.ray_caster_shadows && !original.ray_dynamic_lights && original.lighting_bounce == 1.0f);
    struct Tier { const char* name; int quality, scale, samples; };
    for (const auto& tier : {Tier{"performance",1,50,1}, Tier{"balanced",2,67,2}, Tier{"quality",3,83,4},
                             Tier{"ultra",4,100,8}, Tier{"reference",5,100,1}}) {
        { std::ofstream stream(file); stream << "lighting_preset=" << tier.name << '\n'; }
        const auto preset = pusu::read_settings(file);
        assert(preset.renderer == "vulkan" && preset.ray_tracing && preset.msaa == 0);
        assert(preset.rt_quality == tier.quality && preset.render_scale == tier.scale && preset.rt_samples == tier.samples);
        assert(preset.ray_shadows && preset.ray_reflections && preset.ray_gi && preset.ray_ao);
        assert(preset.ray_gi_filter == (tier.quality != 5) && preset.ray_ao_filter == (tier.quality != 5));
        assert(preset.ray_gi_second_bounce == (tier.quality >= 3) && preset.rt_volume == (tier.quality >= 3));
        assert(preset.ray_caster_shadows && preset.ray_dynamic_lights && preset.lighting_bounce == 1.0f);
        assert(!preset.fsr_upscale && !preset.fsr_frame_generation && preset.temporal_upscale == (tier.scale < 100));
        pusu::write_settings(file, preset);
        same_enhancements(pusu::read_settings(file), preset);
        // Expanded files must accept a new preset without duplicate keys or lost preferences.
        { std::ofstream stream(file, std::ios::app); stream << "lighting_preset=original\n"; }
        const auto expanded = pusu::read_settings(file);
        assert(expanded.renderer == "vulkan" && expanded.ray_tracing);
        same_enhancements(expanded, preset);
    }
    for (const auto& lines : {"ray_gi=0\nrender_scale=77\nlighting_preset=balanced\n",
                              "lighting_preset=balanced\nray_gi=0\nrender_scale=77\n"}) {
        { std::ofstream stream(file); stream << lines; }
        const auto custom = pusu::read_settings(file);
        assert(!custom.ray_gi && custom.render_scale == 77 && custom.ray_ao_filter && custom.rt_quality == 2);
    }
    { std::ofstream stream(file); stream << "lighting_bounce=1.5\nray_caster_shadows=0\nlighting_preset=balanced\n"; }
    const auto dimmed = pusu::read_settings(file);
    assert(dimmed.lighting_bounce == 1.5f && !dimmed.ray_caster_shadows && dimmed.ray_dynamic_lights);
    // The launcher selects a tier by its rt_quality; the name table must stay in that order.
    for (std::size_t quality = 0; quality < pusu::lighting_tiers.size(); ++quality) {
        pusu::Settings tier;
        tier.lighting_bounce = 1.75f;
        pusu::apply_lighting_preset(tier, pusu::lighting_tiers[quality]);
        assert(tier.rt_quality == static_cast<int>(quality) && tier.lighting_bounce == 1.0f);
        assert(tier.ray_tracing == (quality != 0));
        assert(tier.ray_caster_shadows == (quality != 0) && tier.ray_dynamic_lights == (quality != 0));
    }
    rejects([] { pusu::Settings tier; pusu::apply_lighting_preset(tier, "unknown"); });
    for (int scale : {50, 67, 100}) for (bool generate : {false, true}) {
        auto fsr = expected;
        fsr.render_scale = scale;
        fsr.msaa = 0;
        fsr.temporal_upscale = false;
        fsr.fsr_upscale = true;
        fsr.fsr_frame_generation = generate;
        pusu::write_settings(file, fsr);
        const auto saved = pusu::read_settings(file);
        assert(saved.fsr_upscale && saved.fsr_frame_generation == generate && saved.render_scale == scale);
    }
    for (auto mode : pusu::fsr_modes) {
        auto preset = expected;
        preset.fsr_quality = mode;
        pusu::write_settings(file, preset);
        assert(pusu::read_settings(file).fsr_quality == mode);
    }
    { std::ofstream stream(file); stream << "fsr_quality=unknown\n"; }
    rejects([&] { (void)pusu::read_settings(file); });
    // Keep the launcher able to display and clear stale combinations, but never save them.
    for (const auto& stale : {"renderer=opengl\nmsaa=0\nfsr_upscale=1\n",
                              "renderer=vulkan\nmsaa=0\nfsr_frame_generation=1\n",
                              "renderer=vulkan\nmsaa=2\nfsr_upscale=1\n",
                              "renderer=vulkan\nmsaa=0\nfsr_upscale=1\ntemporal_upscale=1\n"}) {
        { std::ofstream stream(file); stream << stale; }
        auto settings = pusu::read_settings(file);
        rejects([&] { pusu::write_settings(file, settings); });
        settings.fsr_upscale = settings.fsr_frame_generation = false;
        pusu::write_settings(file, settings);
        const auto recovered = pusu::read_settings(file);
        assert(!recovered.fsr_upscale && !recovered.fsr_frame_generation);
    }
    for (const auto& key : {"enhanced_ui", "ray_shadows", "ray_reflections", "ray_ao", "ray_gi", "ray_gi_second_bounce", "ray_gi_filter", "ray_contacts", "ray_area_lights", "ray_ao_filter", "ray_caster_shadows", "ray_dynamic_lights", "rt_volume", "auto_exposure", "temporal_upscale", "fsr_upscale", "fsr_frame_generation", "hdr_tonemapping", "virtual_light_enabled"}) {
        for (const auto& value : {"true", "-1", "2"}) {
            { std::ofstream stream(file); stream << key << '=' << value << '\n'; }
            rejects([&] { (void)pusu::read_settings(file); });
        }
        { std::ofstream stream(file); stream << key << "=0\n" << key << "=1\n"; }
        rejects([&] { (void)pusu::read_settings(file); });
    }
    for (int scale : {50, 100}) {
        auto boundary = expected;
        boundary.render_scale = scale;
        pusu::write_settings(file, boundary);
        assert(pusu::read_settings(file).render_scale == scale);
    }
    for (int scale : {49, 101}) {
        auto invalid = expected;
        invalid.render_scale = scale;
        rejects([&] { pusu::write_settings(file, invalid); });
        { std::ofstream stream(file); stream << "render_scale=" << scale << '\n'; }
        rejects([&] { (void)pusu::read_settings(file); });
    }
    struct IntRange { const char* key; int pusu::Settings::*field; int low, high; };
    for (const auto& range : {IntRange{"water_quality", &pusu::Settings::water_quality, 0, 1},
                              IntRange{"rt_quality", &pusu::Settings::rt_quality, 0, 5},
                              IntRange{"rt_debug", &pusu::Settings::rt_debug, 0, 22},
                              IntRange{"rt_samples", &pusu::Settings::rt_samples, 1, 16},
                              IntRange{"frame_rate_cap", &pusu::Settings::frame_rate_cap, 20, 360}}) {
        auto config = expected;
        for (int endpoint : {range.low, range.high}) {
            config.*range.field = endpoint;
            pusu::write_settings(file, config);
            assert(pusu::read_settings(file).*range.field == endpoint);
        }
        for (int invalid : {range.low - 1, range.high + 1}) {
            config.*range.field = invalid;
            rejects([&] { pusu::write_settings(file, config); });
            { std::ofstream stream(file); stream << range.key << '=' << invalid << '\n'; }
            rejects([&] { (void)pusu::read_settings(file); });
        }
    }
    struct Range { const char* key; float pusu::Settings::*field; float low, high; };
    for (const auto& range : {
        Range{"exposure_ev", &pusu::Settings::exposure_ev, -8, 8},
        Range{"rt_radius", &pusu::Settings::rt_radius, 1, 1024},
        Range{"lighting_bounce", &pusu::Settings::lighting_bounce, 0, 2},
        Range{"sun_angle", &pusu::Settings::sun_angle, 0, 20},
        Range{"sky_strength", &pusu::Settings::sky_strength, 0, 16},
        Range{"adaptation_speed", &pusu::Settings::adaptation_speed, .01f, 20},
        Range{"virtual_light_azimuth", &pusu::Settings::virtual_light_azimuth, 0, 360},
        Range{"virtual_light_elevation", &pusu::Settings::virtual_light_elevation, -90, 90},
        Range{"virtual_light_red", &pusu::Settings::virtual_light_red, 0, 1},
        Range{"virtual_light_green", &pusu::Settings::virtual_light_green, 0, 1},
        Range{"virtual_light_blue", &pusu::Settings::virtual_light_blue, 0, 1},
        Range{"virtual_light_strength", &pusu::Settings::virtual_light_strength, 0, 16}}) {
        for (float endpoint : {range.low, range.high}) {
            auto boundary = expected;
            boundary.*range.field = endpoint;
            pusu::write_settings(file, boundary);
            assert(pusu::read_settings(file).*range.field == endpoint);
        }
        for (const auto& value : {"nan", "inf", "-inf", "0 trailing"}) {
            { std::ofstream stream(file); stream << range.key << '=' << value << '\n'; }
            rejects([&] { (void)pusu::read_settings(file); });
        }
        for (float invalid : {range.low - .01f, range.high + .01f,
                              std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            pusu::write_settings(file, expected);
            auto bad = expected;
            bad.*range.field = invalid;
            rejects([&] { pusu::write_settings(file, bad); });
            // A rejected save must leave every published enhancement preference intact.
            same_enhancements(pusu::read_settings(file), expected);
            { std::ofstream stream(file); stream << range.key << '=' << invalid << '\n'; }
            rejects([&] { (void)pusu::read_settings(file); });
        }
    }
    { std::ofstream stream(file); stream << "mouse_sensitivity=-100\n"; }
    assert(pusu::read_settings(file).mouse_sensitivity == -100.0f);
    { std::ofstream stream(file); stream << "mouse_sensitivity=100\n"; }
    assert(pusu::read_settings(file).mouse_sensitivity == 100.0f);
    { std::ofstream stream(file); stream << "# partial settings use defaults\r\nwidth = 1600\r\nvsync = 0\n"; }
    assert(pusu::read_settings(file).width == 1600 && !pusu::read_settings(file).vsync);
    { std::ofstream stream(file, std::ios::binary); stream.write("width=1600\0", 11); }
    rejects([&] { (void)pusu::read_settings(file); });
    const auto link = root / "linked.ini";
    std::filesystem::create_symlink(file, link);
    rejects([&] { (void)pusu::read_settings(link); });
    rejects([&] { pusu::write_settings(link, expected); });
    expected.gamma = std::numeric_limits<float>::infinity();
    rejects([&] { pusu::write_settings(file, expected); });
    assert(::setenv("XDG_DATA_HOME", root.c_str(), 1) == 0);
    assert(::setenv("XDG_CONFIG_HOME", root.c_str(), 1) == 0);
    assert(pusu::user_data_directory() == root / "pusu");
    assert(pusu::user_settings_file() == root / "pusu/settings.ini");
    assert(::setenv("XDG_CONFIG_HOME", "relative", 1) == 0);
    rejects([&] { (void)pusu::user_settings_file(); });
}
