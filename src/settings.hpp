#pragma once

#include <array>
#include <filesystem>
#include <string>
#include <string_view>

namespace pusu {

// First five entries follow AMD's FfxApiUpscaleQualityMode order.
inline constexpr std::array fsr_modes{"native","quality","balanced","performance","ultra_performance","custom"};
// Lighting tier names for lighting_preset. The index is the tier's rt_quality.
inline constexpr std::array lighting_tiers{"original","performance","balanced","quality","ultra","reference"};

struct Settings {
    std::string renderer{"opengl"};
    int width{1280}, height{720};
    bool fullscreen{}, vsync{true};
    int display_index{-1}, refresh_hz{};
    bool gamepad{true};
    bool buffer_use{};
    // Dead enemies fall as physical bodies after their dying animation.
    // Off keeps the original frozen last frame.
    bool ragdolls{true};
    // Horizontal FOV at 4:3; preserve its vertical FOV as the viewport widens.
    float reference_fov{90.0f};
    // Original -100..100 slider; the controller applies its piecewise mapping.
    float mouse_sensitivity{0.0f};
    int msaa{4}, anisotropy{8};
    float gamma{1.0f};
    bool bloom{true}, ray_tracing{true};
    // Vulkan-only preferences survive OpenGL launches without affecting GL.
    int render_scale{100}; // Percentage of each drawable dimension for the 3D scene.
    // Steady frame-rate cap ("Kare sınırı"): 0 off, else frames per second (20..360).
    int frame_rate_cap{};
    bool ray_shadows{true}, ray_reflections{true}, ray_ao{}, ray_gi{}, ray_gi_second_bounce{}, ray_gi_filter{}, ray_contacts{}, ray_area_lights{}, ray_ao_filter{}, hdr_tonemapping{true}, temporal_upscale{};
    // Physical pipeline only (rt_quality 1-5): shadows cast by characters and
    // objects, and light from muzzle flashes and explosions.
    bool ray_caster_shadows{true}, ray_dynamic_lights{true};
    float lighting_bounce{1.0f}; // Strength of traced bounce light, 0..2.
    bool fsr_upscale{}, fsr_frame_generation{};
    std::string fsr_quality{"custom"}; // Existing profiles use render_scale.
    float exposure_ev{0.0f};
    // Zero retains the legacy Vulkan path, including existing RT profiles.
    int rt_quality{}, rt_debug{}, rt_samples{2};
    int rt_max_height{}; // Optional cap on the scaled world, never the UI or FSR input.
    float rt_radius{22.0f}; // AO radius in world units.
    float sun_angle{0.53f}; // Full angular diameter in degrees.
    float sky_strength{1.0f};
    bool rt_volume{}, auto_exposure{};
    float adaptation_speed{1.5f};
    // Explicit enhancement; original baked lighting is never a runtime sun.
    bool virtual_light_enabled{};
    float virtual_light_azimuth{0.0f}, virtual_light_elevation{60.0f};
    float virtual_light_red{1.0f}, virtual_light_green{1.0f}, virtual_light_blue{1.0f};
    float virtual_light_strength{0.25f};
    bool enhanced_ui{};
    // Vulkan-only: 0 draws the authored liquid passes, 1 the enhanced water surface.
    int water_quality{1};
    bool restore_opening_dialogue{};
    float master_volume{1.0f}, sfx_volume{0.75f}, music_volume{0.75f};
    bool operator==(const Settings&) const = default;
};

// Strict key=value native configuration. Missing file uses these defaults;
// malformed or out-of-range values produce a useful error, not silent repair.
Settings read_settings(const std::filesystem::path& path);
// Check feature combinations after any renderer override. Reading remains
// permissive here so that a stale selection can be corrected in the launcher.
void validate_fsr(const Settings& settings);
// Everything write_settings accepts: ranges, renderer name and the FSR rules.
void validate_settings(const Settings& settings);
// Set one settings.ini key from its text form, with the file's parsing rules.
// "lighting_preset" applies apply_lighting_preset. Unknown keys and bad values throw.
void assign_setting(Settings& settings, std::string_view key, std::string_view value);
void validate_lighting(const Settings& settings);
// Set every lighting field to one of lighting_tiers; an unknown name throws.
// A settings file applies this through lighting_preset, the launcher through
// its presets and Lighting quality list.
void apply_lighting_preset(Settings& settings, std::string_view name);
void write_settings(const std::filesystem::path& path, const Settings& settings);
std::filesystem::path user_data_directory();
std::filesystem::path user_settings_file();

} // namespace pusu
