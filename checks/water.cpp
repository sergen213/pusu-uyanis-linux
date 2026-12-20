#include "water.hpp"

#include <cassert>
#include <cmath>
#include <vector>

using namespace pusu;

namespace {
MaterialPass image_pass(bool blend = true) {
    MaterialPass pass;
    pass.source_mode = MaterialSourceMode::image;
    pass.blend = blend;
    return pass;
}
MaterialPass cube_pass(bool blend) {
    MaterialPass pass;
    pass.source_mode = MaterialSourceMode::cube;
    pass.blend = blend;
    return pass;
}
} // namespace

int main() {
    // Classification: the liquid family only, and only members that draw something.
    {
        const std::vector<MaterialPass> pool{image_pass(), cube_pass(true)};
        assert(water_look("textures/3te_liquid/shd_dirty_water_04", pool).kind == WaterKind::still);
        assert(water_look("TEXTURES/3TE_LIQUID/SHD_GREEN_WATER_01", pool).kind == WaterKind::still);
        assert(water_look("textures/3te_liquid/shd_sea_01_2", {}).kind == WaterKind::none);
        assert(water_look("textures/3te_effect/shd_waterfall_01", pool).kind == WaterKind::none);
        assert(water_look("textures/3te_floor_tiled/shd_tiled_floor_02_water", pool).kind == WaterKind::none);
        assert(water_look("3te_objects/kuvet_su", pool).kind == WaterKind::none);
        // Puddles ripple less than pools, and nothing still reaches the reference pool's slopes.
        const auto puddle = water_look("textures/3te_liquid/shd_dirty_water_01", pool);
        const auto basin = water_look("textures/3te_liquid/shd_dirty_water_04", pool);
        assert(puddle.ripple > 0 && puddle.ripple < basin.ripple && basin.ripple < 1);
    }
    {
        // "tcmod scale 1 2" then "tcmod scroll .01 -.1": the authored stream.
        auto base = image_pass();
        base.tc_mods.push_back({MaterialTcModKind::scale, {1, 2}});
        base.tc_mods.push_back({MaterialTcModKind::scroll, {0.01f, -0.1f}});
        const std::vector<MaterialPass> canal{base, cube_pass(true)};
        const auto look = water_look("textures/3te_liquid/shd_kanal_suyu", canal);
        assert(look.kind == WaterKind::flowing);
        assert(std::abs(look.scroll.x - 0.01f) < 1e-6f && std::abs(look.scroll.y + 0.1f) < 1e-6f);
        // A scale listed after the scroll stretches the travelling image instead.
        auto swapped = image_pass();
        swapped.tc_mods.push_back({MaterialTcModKind::scroll, {0.2f, 0}});
        swapped.tc_mods.push_back({MaterialTcModKind::scale, {4, 4}});
        const auto stretched = water_look("textures/3te_liquid/shd_new_stream", std::vector<MaterialPass>{swapped});
        assert(stretched.kind == WaterKind::flowing && std::abs(stretched.scroll.x - 0.05f) < 1e-6f);
        // An opaque environment pass first is the open sea, with a swell.
        const std::vector<MaterialPass> sea{cube_pass(false), image_pass()};
        const auto open = water_look("textures/3te_liquid/shd_sea_haydarpasa", sea);
        assert(open.kind == WaterKind::sea && open.swell > 0);
    }
    // The recorder keeps the newest events and never reuses a serial.
    {
        WaterEvents events;
        for (int i = 0; i < 100; ++i) events.emit({float(i), 0, 0}, {0, 0, -1}, 0.25f);
        events.emit({0, 0, 0}, {0, 0, -1}, 0.0f); // no strength: not an event
        const auto recent = events.recent();
        assert(recent.size() == 64 && recent.front().serial == 37 && recent.back().serial == 100);
        assert(recent.back().position.x == 99.0f);
        events.clear();
        events.emit({1, 2, 3}, {0, 0, -1}, 2.0f);
        assert(events.recent().size() == 1 && events.recent()[0].serial == 101 && events.recent()[0].strength == 1.0f);
    }
    // The wave field: rests until something meets a water surface, takes each event once, then rests again.
    {
        using namespace water_field;
        const Sheet pool{{{0, 0, 100}, {400, 300, 100}}};
        const std::vector<Sheet> surfaces{pool};
        const Vec3 focus{200, 150, 160};
        Stepper stepper;
        assert(!stepper.frame(1.0, focus, surfaces, {}, {}));
        // A step on dry ground beside the pool, and one on a walkway far above it, leave it at rest.
        const std::vector<WaterDisturbance> dry{{{600, 150, 90}, {0, 0, -1}, 0.25f, 1}, {{200, 150, 260}, {0, 0, -1}, 0.25f, 2}};
        assert(!stepper.frame(1.1, focus, surfaces, dry, {}) && !stepper.active());
        // A shot that ends on the bed 20 units under the surface entered the water further back along its path.
        const float slant = std::sqrt(0.5f);
        const std::vector<WaterDisturbance> shot{dry[0], dry[1], {{200, 150, 80}, {slant, 0, -slant}, 0.6f, 3}};
        const auto first = stepper.frame(1.2, focus, surfaces, shot, {});
        assert(first && stepper.active() && first->kicks.size() == 1 && first->bodies.empty());
        assert(first->push.cfg[3] == 1 && first->push.par[0] == 0.0f); // starts from rest
        assert(std::abs(first->kicks[0].x - 180.0f) < 0.01f && std::abs(first->kicks[0].y - 150.0f) < 0.01f);
        assert(first->kicks[0].amplitude < 0 && first->kicks[0].sigma > 0 && first->rest_z == 100.0f);
        // The detail field gets the same impact at its true, much narrower width, at the same point.
        assert(first->detail_kicks.size() == 1 && first->detail_kicks[0].amplitude < 0 &&
               first->detail_kicks[0].sigma < 0.5f * first->kicks[0].sigma && (first->detail.cfg[3] & 1) &&
               std::abs(first->detail_kicks[0].x - 180.0f) < 0.01f && first->detail.phys[3] > 0 && first->push.phys[3] == 0);
        // The same list shown again makes no second kick; the field keeps running on its own.
        const auto second = stepper.frame(1.2 + 1.0 / 60, focus, surfaces, shot, {});
        assert(second && second->kicks.empty() && second->push.cfg[3] == 0);
        assert(std::abs(second->push.par[0] - 1.0f / 60) < 1e-4f);
        // A hitch does not run the waves for seconds, and a still clock holds them.
        const auto hitch = stepper.frame(3.0, focus, surfaces, shot, {});
        assert(hitch && hitch->push.par[0] <= 1.0f / 15 + 1e-6f);
        const auto held = stepper.frame(3.0, focus, surfaces, shot, {});
        assert(held && held->push.par[0] == 0.0f);
        // Left alone it comes to rest, counted from the last thing that touched it.
        assert(stepper.frame(1.2 + idle_seconds - 0.1, focus, surfaces, shot, {}));
        assert(!stepper.frame(1.2 + idle_seconds + 0.1, focus, surfaces, shot, {}) && !stepper.active());
    }
    {
        using namespace water_field;
        const std::vector<Sheet> surfaces{{{{0, 0, 100}, {400, 300, 100}}}};
        const Vec3 focus{200, 150, 160};
        Stepper stepper;
        // A body standing ankle deep presses a dip no deeper than the water allows, and breathes a ring now and then.
        std::vector<WaterWader> waders{{{100, 100, 94}, 11.0f, 98.0f, 7}};
        const auto standing = stepper.frame(10.0, focus, surfaces, {}, waders);
        assert(standing && standing->bodies.size() == 1 && standing->kicks.empty());
        assert(standing->bodies[0].draft > 0 && standing->bodies[0].draft <= 0.6f * 6.0f + 1e-4f && standing->bodies[0].wall == 1.0f);
        std::size_t rings = 0;
        for (int frame = 1; frame <= 120; ++frame) {
            const auto step = stepper.frame(10.0 + frame / 30.0, focus, surfaces, {}, waders);
            assert(step && step->bodies.size() == 1);
            rings += step->kicks.size();
        }
        assert(rings >= 2 && rings <= 4);
        // Walking through the pool carries its speed, stops reflecting like a post and stops the idle rings.
        rings = 0;
        for (int frame = 121; frame <= 150; ++frame) {
            waders[0].feet.x += 3.0f; // 90 units a second
            const auto step = stepper.frame(10.0 + frame / 30.0, focus, surfaces, {}, waders);
            assert(step && step->bodies.size() == 1);
            if (frame > 121) assert(std::abs(step->bodies[0].vx - 90.0f) < 1.0f && step->bodies[0].wall < 0.1f);
            rings += step->kicks.size();
        }
        assert(rings == 0);
        // The legs' fine wake depends on the distance walked, not on the frame rate.
        const auto wake = [&](int rate) {
            Stepper walker;
            std::vector<WaterWader> legs{{{100, 100, 94}, 11.0f, 98.0f, 7}};
            float sum = 0;
            for (int frame = 0; frame <= rate; ++frame) {
                legs[0].feet.x = 100.0f + 90.0f * float(frame) / float(rate);
                const auto step = walker.frame(20.0 + double(frame) / rate, focus, surfaces, {}, legs);
                assert(step);
                for (const auto& kick : step->detail_kicks) sum += kick.amplitude;
            }
            return sum;
        };
        const float slow = wake(30), fast = wake(144);
        assert(slow < 0 && std::abs(fast - slow) < 0.05f * std::abs(slow));
        // Stepping out of the pool ends the body; standing on a bridge high over it never starts one.
        waders[0].feet = {600, 100, 94};
        const auto left = stepper.frame(15.1, focus, surfaces, {}, waders);
        assert(left && left->bodies.empty());
        Stepper bridge;
        const std::vector<WaterWader> high{{{100, 100, 220}, 11.0f, 98.0f, 9}};
        assert(!bridge.frame(1.0, focus, surfaces, {}, high));
    }
    // The open water the field may carry waves over: sheets at its height reaching into its window. The next room's
    // pool at the same height counts; a pool a floor below and one far outside the window do not.
    {
        using namespace water_field;
        const std::vector<Sheet> surfaces{{{{0, 0, 100}, {400, 300, 100}}}, {{{420, 0, 104}, {700, 300, 104}}},
                                          {{{0, 0, -300}, {400, 300, -300}}}, {{{9000, 0, 100}, {9400, 300, 100}}}};
        Stepper stepper;
        const std::vector<WaterDisturbance> shot{{{200, 150, 100}, {0, 0, -1}, 0.6f, 1}};
        const auto step = stepper.frame(1.0, {200, 150, 160}, surfaces, shot, {});
        assert(step && step->sheets.size() == 2);
        assert(step->sheets[0] == (SheetRect{0, 0, 400, 300}) && step->sheets[1] == (SheetRect{420, 0, 700, 300}));
    }
    // Sur ici: the player wades the canal while someone stands in a pool on a floor far below. The field stays on the
    // canal the whole walk: the other pool's body and its breathing rings neither move it nor start it over.
    {
        using namespace water_field;
        const std::vector<Sheet> surfaces{{{{-2752, 224, 44}, {4780, 384, 44}}}, {{{-1982, 1066, -529}, {-1754, 1390, -529}}}};
        Stepper stepper;
        int resets = 0;
        for (int frame = 0; frame <= 300; ++frame) {
            const float x = 600 + 6.0f * float(frame); // 180 units a second, the camera a little behind and above
            const std::vector<WaterWader> waders{{{x, 304, 20}, 11, 98, 1}, {{-1850, 1200, -560}, 11, 98, 5}};
            const auto step = stepper.frame(24.5 + frame / 30.0, {x - 200, 304, 150}, surfaces, {}, waders);
            assert(step && step->rest_z == 44.0f && step->bodies.size() == 1 && step->bodies[0].x == x);
            for (const auto& kick : step->kicks) assert(kick.y > 200);
            resets += step->push.cfg[3] & 1;
        }
        assert(resets == 1);
        // Shots into the far pool while the view is on the canal: dropped, not kicked late.
        const std::vector<WaterDisturbance> far{{{-1850, 1200, -540}, {0, 0, -1}, 0.6f, 1}};
        const auto canal = stepper.frame(35.0, {2200, 304, 150}, surfaces, far, {});
        assert(canal && canal->kicks.empty() && canal->rest_z == 44.0f);
        // Down in the pool's room the field follows the view there, once, and holds it there.
        const std::vector<WaterDisturbance> splash{far[0], {{-1850, 1200, -540}, {0, 0, -1}, 0.6f, 2}};
        const auto pool = stepper.frame(36.0, {-1850, 1300, -450}, surfaces, splash, {});
        assert(pool && pool->rest_z == -529.0f && (pool->push.cfg[3] & 1) && pool->kicks.size() == 1);
        const auto held = stepper.frame(36.1, {-1850, 1300, -450}, surfaces, splash, {});
        assert(held && held->rest_z == -529.0f && !(held->push.cfg[3] & 1) && held->kicks.empty());
    }
    // With no water in view the field rests and drops what happened meanwhile; looking back kicks nothing late.
    {
        using namespace water_field;
        const std::vector<Sheet> surfaces{{{{0, 0, 100}, {400, 300, 100}}}};
        Stepper stepper;
        const std::vector<WaterDisturbance> shot{{{200, 150, 100}, {0, 0, -1}, 0.6f, 1}};
        assert(stepper.frame(1.0, {200, 150, 160}, surfaces, shot, {}) && stepper.active());
        const std::vector<WaterDisturbance> unseen{shot[0], {{100, 100, 100}, {0, 0, -1}, 0.6f, 2}};
        stepper.skip(unseen);
        assert(!stepper.active());
        assert(!stepper.frame(1.5, {200, 150, 160}, surfaces, unseen, {}));
    }
    return 0;
}
