#pragma once

#include "resources.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace pusu {

// Enhanced water (settings water_quality=1, Vulkan). The authored liquid
// family keeps its geometry, tint, opacity and scroll; only its shading and
// the wave field riding on it are new. See docs/WATER.md.
inline constexpr float water_units_per_metre = 55.0f; // chr_* meshes stand 98 units tall

enum class WaterKind : std::uint8_t { none, still, flowing, sea };
struct WaterLook {
    WaterKind kind{WaterKind::none};
    // Slope scale of the two calm noise layers (1 = OpenUnderworld's pool).
    float ripple{};
    // Slow long swell added on open seas only, in world units of height.
    float swell{};
    // Authored base-pass scroll as raw texture units per second.
    Vec2 scroll{};
};
// Classify by shader name and authored passes. Anything that is not a visible
// liquid surface (falls, wet decals, sinks, zero-pass markers) returns none.
WaterLook water_look(std::string_view shader_name, std::span<const MaterialPass> passes);

// One recent disturbance of some surface: a footstep, a landing, a bullet or a
// colliding particle. The renderer keeps only those that meet a water surface.
struct WaterDisturbance {
    Vec3 position{}, direction{};
    float strength{}; // 1 a body falling in, 0.6 a bullet, 0.25 a step, 0.05 a drop
    std::uint64_t serial{};
};
// A standing or walking character: feet position, body radius and height.
struct WaterWader {
    Vec3 feet{};
    float radius{11.0f}, height{98.0f};
    std::uint64_t id{};
};
// Game-side recorder. Serials only grow, so a consumer applies each event once
// however many frames show it.
class WaterEvents {
public:
    void emit(Vec3 position, Vec3 direction, float strength);
    void clear() noexcept { count_ = 0; }
    std::span<const WaterDisturbance> recent() const noexcept { return {events_.data(), count_}; }
private:
    std::array<WaterDisturbance, 64> events_{};
    std::size_t count_{};
    std::uint64_t serial_{};
};

// The interactive wave field: a square window of cells that follows the view.
// Port of OpenUnderworld's render/WaterField stepper (Tessendorf eWave).
namespace water_field {
inline constexpr int cells = 512;
inline constexpr float cell_size = 4.0f; // world units: about 7 cm
inline constexpr std::size_t max_kicks = 256, max_bodies = 64, max_sheets = 256;
inline constexpr float gravity = 9.81f, tension = 0.073f / 1000.0f;
inline constexpr float base_damping = 0.08f, viscosity = 3e-4f, grid_damping = 6.0f;
inline constexpr float sponge = 8.0f, sponge_cells = 32.0f, steep_max = 0.577f;
inline constexpr double idle_seconds = 12.0;
// The detail field: a second window of the same size and stepper, cells of 2.3 cm (11.6 m across) round the view.
// It carries only the short ripples the main field cannot hold (wavelengths under about 30 cm): the main field keeps
// every ring's swell, its speed and its life, the detail field the trains of fine ripples that follow each kick, and
// the whitewater's fine texture. Its kicks are the impacts' true widths, a few centimetres; waves longer than
// detail_cut are removed there, so the two fields never carry the same wave twice. A wading body's legs push a
// row of small kicks into it, the fine wake.
inline constexpr float detail_cell_size = 1.25f;      // world units
inline constexpr float detail_cut = 2.0f * 3.14159265f / 0.32f; // rad/m: longer waves belong to the main field
inline constexpr float detail_viscosity = 2.5e-5f;    // m^2/s: a 6 cm ripple fades in about 1.6 s, 15 cm ones in six
struct Kick { float x{}, y{}, amplitude{}, sigma{}; };
struct Body { float x{}, y{}, radius{}, draft{}, vx{}, vy{}, wall{}, pad{}; };
// water_field.comp push constants.
struct Push {
    std::array<std::int32_t, 4> cfg{}; // pass, window shift x, y (cells), flags (1 = reset)
    std::array<float, 4> par{};        // dt (s), depth (m), cell (m), steepness limit
    std::array<float, 4> win{};        // origin x, y (world), cell (world units), units per metre
    std::array<float, 4> phys{};       // g, sigma / rho, sponge rate, detail cut (rad/m; 0 = the main field)
    std::array<float, 4> damp{};       // base rate, viscosity, grid-scale rate, sponge width (cells)
};
static_assert(sizeof(Push) == 80 && sizeof(Kick) == 16 && sizeof(Body) == 32);
// A horizontal water surface the field may ride on.
struct Sheet { Bounds bounds{}; };
// The open water of the window: world rectangles (minimum x, y, maximum x, y) of the sheets at the field's rest
// height. Cells outside every one are walls that reflect the waves. Empty means no mask (too many sheets).
using SheetRect = std::array<float, 4>;
struct Frame {
    Push push{};
    std::span<const Kick> kicks;
    Push detail{};                    // the detail field's step: same clock, rest and reset as push
    std::span<const Kick> detail_kicks;
    std::span<const Body> bodies;
    std::span<const SheetRect> sheets;
    float rest_z{};
};
class Stepper {
public:
    // Returns the frame's simulation step, or nullopt while the field rests.
    // `look` is the view direction's level part (not normalised): the detail window sits ahead of the view along it,
    // over the water in front of the camera rather than under it.
    std::optional<Frame> frame(double seconds, Vec3 focus, std::span<const Sheet> surfaces,
                               std::span<const WaterDisturbance> events, std::span<const WaterWader> waders,
                               Vec2 look = {});
    void reset() noexcept { *this = {}; }
    // No water in view: take this frame's events as seen and let the field rest, so nothing kicks late.
    void skip(std::span<const WaterDisturbance> events) noexcept {
        for (const auto& event : events) consumed_ = std::max(consumed_, event.serial);
        active_ = false;
    }
    bool active() const noexcept { return active_; }
    Vec2 origin() const noexcept { return {corner_[0] * cell_size, corner_[1] * cell_size}; }
    Vec2 detail_origin() const noexcept { return {detail_corner_[0] * detail_cell_size, detail_corner_[1] * detail_cell_size}; }
    float rest_z() const noexcept { return rest_z_; }
private:
    struct Bob { std::uint64_t id{}; double last{}, seen{}; Vec3 feet{}; };
    bool active_{}, has_rest_{};
    std::array<int, 2> corner_{}, detail_corner_{};
    float rest_z_{};
    double time_{}, last_input_{-1.0e9};
    std::uint64_t consumed_{};
    std::vector<Kick> kicks_, detail_kicks_;
    std::vector<Body> bodies_;
    std::vector<SheetRect> sheets_;
    std::vector<Sheet> level_; // the sheets at the field's height
    std::vector<Bob> bobs_;
};
} // namespace water_field

} // namespace pusu
