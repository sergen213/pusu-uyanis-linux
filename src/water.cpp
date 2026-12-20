#include "water.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pusu {
namespace {
char fold(char c) noexcept { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
bool same(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return fold(x) == fold(y); });
}
bool family(std::string_view name, std::string_view prefix) noexcept {
    return name.size() > prefix.size() && same(name.substr(0, prefix.size()), prefix);
}
// Authored exceptions to the family rules below. Ripple 1 is OpenUnderworld's
// pool; this game's water is mostly still, so everything sits well under it.
struct Override { std::string_view name; WaterKind kind; float ripple, swell; };
constexpr Override overrides[]{
    {"textures/3te_liquid/shd_kanal_suyu", WaterKind::flowing, 0.50f, 0.0f},      // Sur ici canal, the only stream
    {"textures/3te_liquid/shd_sea_haydarpasa", WaterKind::sea, 0.80f, 5.0f},      // open harbour
    {"textures/3te_liquid/shd_sea_01", WaterKind::sea, 0.80f, 5.0f},              // open Black Sea
    {"textures/3te_liquid/shd_sea_03", WaterKind::still, 0.40f, 0.0f},            // sheltered cave mouth
    {"textures/3te_liquid/shd_dirty_water_01", WaterKind::still, 0.16f, 0.0f},    // small puddles
    {"textures/3te_liquid/shd_dirty_water_07", WaterKind::still, 0.16f, 0.0f},
};
float smoothstep(float a, float b, float x) noexcept {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

WaterLook water_look(std::string_view name, std::span<const MaterialPass> passes) {
    // Zero-pass members of the family are sound markers and hidden sea copies.
    if (passes.empty() || !family(name, "textures/3te_liquid/")) return {};
    WaterLook look;
    look.kind = WaterKind::still;
    look.ripple = 0.25f;
    for (const auto& pass : passes) {
        if (pass.source_mode != MaterialSourceMode::image) continue;
        float scale_u = 1, scale_v = 1;
        for (auto mod = pass.tc_mods.rbegin(); mod != pass.tc_mods.rend(); ++mod) {
            if (mod->kind == MaterialTcModKind::scale) { scale_u *= mod->values[0]; scale_v *= mod->values[1]; }
            else if (mod->kind == MaterialTcModKind::scroll && scale_u != 0 && scale_v != 0) {
                // texture_matrix() subtracts the scroll, so the image itself travels along +scroll.
                look.scroll = {mod->values[0] / scale_u, mod->values[1] / scale_v};
                if (look.scroll.x != 0 || look.scroll.y != 0) { look.kind = WaterKind::flowing; look.ripple = 0.5f; }
            }
        }
        break;
    }
    // An unblended first environment pass is the authored opaque open sea.
    if (passes.front().source_mode == MaterialSourceMode::cube && !passes.front().blend) {
        look.kind = WaterKind::sea; look.ripple = 0.8f; look.swell = 5.0f;
    }
    for (const auto& entry : overrides)
        if (same(name, entry.name)) { look.kind = entry.kind; look.ripple = entry.ripple; look.swell = entry.swell; }
    return look;
}

void WaterEvents::emit(Vec3 position, Vec3 direction, float strength) {
    if (!(strength > 0) || !std::isfinite(position.x + position.y + position.z)) return;
    if (count_ == events_.size()) { std::move(events_.begin() + 1, events_.end(), events_.begin()); --count_; }
    events_[count_++] = {position, direction, std::min(strength, 1.0f), ++serial_};
}

namespace water_field {
namespace {
constexpr float metre = water_units_per_metre;
// OpenUnderworld game/Water.cpp body and kick scales, in metres.
constexpr float legs = 0.22f * metre, draft = 0.07f * metre, stroke_draft = 0.15f * metre, stroke_speed = 1.5f * metre;
constexpr float wall_slow = 0.2f * metre, wall_fast = 1.0f * metre;
constexpr float bob = 0.088f * metre, bob_sigma = 1.4f * legs;
// Detail field: crater depth of a strength 1 impact, and the legs' fine wake (dip per metre walked, width).
constexpr float detail_depth = 0.1f, wake_depth = 0.3f, wake_sigma = 0.035f * metre;
const Sheet* surface_at(std::span<const Sheet> surfaces, Vec3 point, float below, float above) {
    const Sheet* best = nullptr;
    for (const auto& s : surfaces) {
        const float z = s.bounds.maximum.z;
        if (point.x < s.bounds.minimum.x - 2 || point.x > s.bounds.maximum.x + 2 ||
            point.y < s.bounds.minimum.y - 2 || point.y > s.bounds.maximum.y + 2) continue;
        if (point.z < z - below || point.z > z + above) continue;
        if (!best || std::abs(z - point.z) < std::abs(best->bounds.maximum.z - point.z)) best = &s;
    }
    return best;
}
// Distance from the view to a sheet: to the nearest point of its top rectangle.
float sheet_distance(const Sheet& s, Vec3 p) {
    const float x = std::clamp(p.x, s.bounds.minimum.x, s.bounds.maximum.x), y = std::clamp(p.y, s.bounds.minimum.y, s.bounds.maximum.y);
    return std::hypot(p.x - x, p.y - y, p.z - s.bounds.maximum.z);
}
// A second water takes the field over only when it lies this much nearer than the one carrying it, so a view
// between two pools does not hand the field back and forth.
constexpr float switch_margin = 2.0f * metre;
} // namespace

std::optional<Frame> Stepper::frame(double seconds, Vec3 focus, std::span<const Sheet> surfaces,
                                    std::span<const WaterDisturbance> events, std::span<const WaterWader> waders,
                                    Vec2 look) {
    kicks_.clear(); detail_kicks_.clear(); bodies_.clear();
    // The field rides on the water nearest the view, whatever happens on other water elsewhere in the level. Only
    // what meets that water inside the field's window touches it: a body standing in a pool on another floor, or far
    // along the level, neither moves the field to its height nor keeps it awake.
    float rest = rest_z_;
    {
        const Sheet* best = nullptr;
        float best_distance = 0, current = std::numeric_limits<float>::infinity();
        for (const auto& s : surfaces) {
            const float d = sheet_distance(s, focus);
            if (!best || d < best_distance) { best = &s; best_distance = d; }
            if (std::abs(s.bounds.maximum.z - rest_z_) <= 8.0f) current = std::min(current, d);
        }
        if (!best) { skip(events); time_ = seconds; return std::nullopt; }
        if (!has_rest_ || best_distance + switch_margin < current) { rest = best->bounds.maximum.z; has_rest_ = true; }
    }
    const float half = 0.5f * cells * cell_size;
    const std::array<int, 2> corner{int(std::lround((focus.x - half) / cell_size)), int(std::lround((focus.y - half) / cell_size))};
    const float x0 = corner[0] * cell_size, y0 = corner[1] * cell_size, x1 = x0 + cells * cell_size, y1 = y0 + cells * cell_size;
    const auto in_window = [&](float x, float y, float reach) { return x > x0 - reach && x < x1 + reach && y > y0 - reach && y < y1 + reach; };
    // The detail window reaches from just behind the camera to about ten metres ahead of it when it looks level.
    const float detail_half = 0.5f * cells * detail_cell_size, ahead = 0.7f * detail_half;
    const std::array<int, 2> detail_corner{int(std::lround((focus.x + look.x * ahead - detail_half) / detail_cell_size)),
                                           int(std::lround((focus.y + look.y * ahead - detail_half) / detail_cell_size))};
    const float dx0 = detail_corner[0] * detail_cell_size, dy0 = detail_corner[1] * detail_cell_size;
    const float dx1 = dx0 + cells * detail_cell_size, dy1 = dy0 + cells * detail_cell_size;
    auto detail_kick = [&](float x, float y, float amplitude, float sigma) {
        const float reach = 4.0f * sigma;
        if (x <= dx0 - reach || x >= dx1 + reach || y <= dy0 - reach || y >= dy1 + reach) return;
        if (detail_kicks_.size() < max_kicks) detail_kicks_.push_back({x, y, amplitude, sigma});
    };
    level_.clear();
    for (const auto& s : surfaces)
        if (std::abs(s.bounds.maximum.z - rest) <= 8.0f) level_.push_back(s);
    bool input = false;
    auto kick = [&](float x, float y, float amplitude, float sigma) {
        if (!in_window(x, y, 4.0f * sigma)) return;
        if (kicks_.size() < max_kicks) kicks_.push_back({x, y, amplitude, sigma});
        input = true;
    };
    for (const auto& event : events) {
        if (event.serial <= consumed_) continue;
        consumed_ = event.serial;
        // The trace ends on the bed or on a sound marker; step back along the
        // shot to where it crossed the surface.
        const auto* surface = surface_at(level_, event.position, 72.0f, 12.0f);
        if (!surface) continue;
        const float z = surface->bounds.maximum.z;
        Vec3 entry = event.position;
        if (event.direction.z < -1.0e-3f && event.position.z < z) {
            const float back = (z - event.position.z) / -event.direction.z;
            if (back < 256.0f) { entry.x -= event.direction.x * back; entry.y -= event.direction.y * back; }
        }
        // OpenUnderworld WaterSim::ripple: strength 1 is a 15 cm crater 22 cm wide.
        kick(entry.x, entry.y, -0.155f * metre * std::pow(event.strength, 0.7f), (0.132f + 0.088f * event.strength) * metre);
        // The same impact at its true width: a bullet's 4 cm crater, a foot's 3 cm, a falling body's 5 cm.
        detail_kick(entry.x, entry.y, -detail_depth * metre * std::pow(event.strength, 0.7f), (0.025f + 0.025f * event.strength) * metre);
    }
    std::erase_if(bobs_, [&](const Bob& b) {
        return std::none_of(waders.begin(), waders.end(), [&](const WaterWader& w) { return w.id == b.id; });
    });
    for (const auto& wader : waders) {
        if (!in_window(wader.feet.x, wader.feet.y, 0.0f)) continue;
        const auto* surface = surface_at(level_, {wader.feet.x, wader.feet.y, wader.feet.z + 0.5f * wader.height},
                                         0.5f * wader.height, 0.5f * wader.height - 2.0f);
        if (!surface || bodies_.size() == max_bodies) continue;
        const float z = surface->bounds.maximum.z, depth = z - wader.feet.z;
        if (depth <= 0.5f) continue;
        auto entry = std::find_if(bobs_.begin(), bobs_.end(), [&](const Bob& b) { return b.id == wader.id; });
        // Velocity from the body's own track; a first sighting or a jump of the clock stands still.
        Vec3 velocity{};
        if (entry != bobs_.end() && seconds > entry->seen && seconds - entry->seen < 0.5)
{
            const float inverse = 1.0f / float(seconds - entry->seen);
            velocity = {(wader.feet.x - entry->feet.x) * inverse, (wader.feet.y - entry->feet.y) * inverse, 0.0f};
        }
        const float speed = std::hypot(velocity.x, velocity.y);
        const float dip = std::min(draft + stroke_draft * smoothstep(0.0f, stroke_speed, speed), 0.6f * depth);
        bodies_.push_back({wader.feet.x, wader.feet.y, std::min(wader.radius, legs), dip, velocity.x, velocity.y,
                           1.0f - smoothstep(wall_slow, wall_fast, speed), 0.0f});
        if (entry == bobs_.end()) { bobs_.push_back({wader.id, seconds, seconds, wader.feet}); input = true; continue; }
        if (speed > wall_slow && seconds > entry->seen) {
            // The fine wake: the legs push the water ahead of them, a dip per frame scaled by the distance walked,
            // so the wake is the same at any frame rate.
            const float walked = speed * float(seconds - entry->seen), ux = velocity.x / speed, uy = velocity.y / speed;
            detail_kick(wader.feet.x + ux * 0.8f * std::min(wader.radius, legs), wader.feet.y + uy * 0.8f * std::min(wader.radius, legs),
                        -wake_depth * walked, wake_sigma);
        }
        if (seconds > entry->seen) { entry->seen = seconds; entry->feet = wader.feet; }
        // A standing body breathes a faint ring every 1.2 to 1.5 s, phased per body.
        const double period = 1.2 + 0.3 * double(wader.id % 7) / 6.0;
        if (speed > wall_slow) { entry->last = seconds; input = true; }
        else if (seconds - entry->last >= period) {
            entry->last = seconds;
            kick(wader.feet.x, wader.feet.y, -std::min(bob, 0.5f * depth), bob_sigma);
        }
    }
    if (input) last_input_ = seconds;
    const bool rewound = seconds < time_;
    // A new height (the view moved to other water) starts that water from rest.
    const bool moved = std::abs(rest - rest_z_) > 8.0f;
    if (!input && (!active_ || rewound || moved || seconds - last_input_ > idle_seconds)) {
        active_ = false; time_ = seconds; rest_z_ = rest;
        return std::nullopt;
    }
    std::array<int, 2> shift{corner[0] - corner_[0], corner[1] - corner_[1]};
    std::array<int, 2> detail_shift{detail_corner[0] - detail_corner_[0], detail_corner[1] - detail_corner_[1]};
    const bool reset = !active_ || rewound || moved ||
                       std::abs(shift[0]) >= cells || std::abs(shift[1]) >= cells;
    float dt = float(seconds - time_);
    if (reset) { shift = {0, 0}; detail_shift = {0, 0}; dt = 0; }
    const bool detail_reset = reset || std::abs(detail_shift[0]) >= cells || std::abs(detail_shift[1]) >= cells;
    if (detail_reset) detail_shift = {0, 0};
    dt = std::clamp(dt, 0.0f, 1.0f / 15.0f); // a pause holds the waves, a hitch does not run them for seconds
    active_ = true; corner_ = corner; detail_corner_ = detail_corner; rest_z_ = rest; time_ = seconds;
    Frame out;
    out.push.cfg = {0, shift[0], shift[1], reset ? 1 : 0};
    out.push.par = {dt, 0.3f, cell_size / metre, steep_max};
    out.push.win = {corner[0] * cell_size, corner[1] * cell_size, cell_size, metre};
    out.push.phys = {gravity, tension, sponge, 0.0f};
    out.push.damp = {base_damping, viscosity, grid_damping, sponge_cells};
    out.detail.cfg = {0, detail_shift[0], detail_shift[1], detail_reset ? 1 : 0};
    out.detail.par = {dt, 0.3f, detail_cell_size / metre, steep_max};
    out.detail.win = {dx0, dy0, detail_cell_size, metre};
    out.detail.phys = {gravity, tension, sponge, detail_cut};
    out.detail.damp = {base_damping, detail_viscosity, grid_damping, sponge_cells};
    // Sheets at the rest height that reach into the window (the surface shader's own tolerance).
    sheets_.clear();
    for (const auto& s : surfaces) {
        const auto& b = s.bounds;
        if (std::abs(b.maximum.z - rest) > 24.0f || b.maximum.x < x0 || b.minimum.x > x1 || b.maximum.y < y0 || b.minimum.y > y1) continue;
        if (sheets_.size() == max_sheets) { sheets_.clear(); break; }
        sheets_.push_back({b.minimum.x, b.minimum.y, b.maximum.x, b.maximum.y});
    }
    out.kicks = kicks_; out.detail_kicks = detail_kicks_; out.bodies = bodies_; out.sheets = sheets_; out.rest_z = rest;
    return out;
}
} // namespace water_field

} // namespace pusu
