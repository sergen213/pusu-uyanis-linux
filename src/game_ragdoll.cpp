#include "game.hpp"
#include "ragdoll.hpp"

#include <algorithm>
#include <array>
#include <exception>

namespace pusu {
namespace {
// The dying clip is sampled this long before its end to give every body the
// speed it had in the last animation frames.
constexpr float handoff_seconds = .05f;
}

// Corpse ragdolls are a native visual enhancement behind Settings::ragdolls.
// The original (004164d0, 00414fa0) freezes a body in the last dying frame.
// Game state is never written here: the actor, its animated Part::pose, its
// Model::world and everything saved stay exactly as without ragdolls.

void Game::begin_ragdolls() {
    ragdolls_.reset();
    ragdoll_props_.clear();
    for (auto& e : entities_) e.ragdoll = {};
    if (!settings_.ragdolls || !level_ || !collision_) return;
    // The same brushes the character mover stands on: leaf members with mask 0x200.
    std::vector<std::uint32_t> solid;
    std::vector<std::uint8_t> seen(level_->brushes.size());
    for (const auto brush : level_->leaf_brushes) {
        if (brush >= seen.size() || seen[brush]) continue;
        seen[brush] = 1;
        if (collision_->brush_trace_mask(brush) & 0x200u) solid.push_back(brush);
    }
    ragdolls_ = std::make_unique<RagdollWorld>();
    ragdolls_->load_level(*level_, solid);
}

void Game::drop_ragdoll(std::uint32_t handle, bool decline) {
    if (!handle || handle > entities_.size()) return;
    auto& ragdoll = entities_[handle - 1].ragdoll;
    if (ragdoll.state == Entity::Ragdoll::State::active && ragdolls_) ragdolls_->remove(handle);
    if (ragdoll.state == Entity::Ragdoll::State::none && !decline) return;
    ragdoll = {};
    if (decline) ragdoll.state = Entity::Ragdoll::State::declined;
}

bool Game::start_ragdoll(Entity& e, float interval) {
    using State = Entity::Ragdoll::State;
    auto& ragdoll = e.ragdoll;
    ragdoll.state = State::declined; // One attempt; a refused body keeps the original frozen pose.
    const auto part = std::find_if(e.model.parts.begin(), e.model.parts.end(), [](const Entity::Part& candidate) {
        return candidate.mesh && !candidate.mesh->bones.empty() &&
               candidate.pose.size() == candidate.mesh->bones.size();
    });
    if (part == e.model.parts.end()) return false;
    const Mesh& mesh = *part->mesh;
    const std::size_t bones = mesh.bones.size();
    try {
        std::span<const Matrix> previous;
        if (interval > 0 && part->animation_locals.size() == bones && part->animation_touched.size() == bones) {
            std::array<AnimationLayer, 6> layers{};
            bool sampled = false;
            for (const auto& playback : character_playbacks_) {
                if (!playback.active || playback.entity != e.handle) continue;
                const auto channel = static_cast<std::size_t>(playback.channel);
                if (channel >= part->layer_evaluators.size() || !part->layer_evaluators[channel]) continue;
                layers[channel] = {&*part->layer_evaluators[channel], std::max(0.0f, playback.elapsed - interval),
                                   playback.blend, false, playback.animation_mode == 4 ? 4u : 1u};
                sampled = true;
            }
            if (sampled) {
                ragdoll_previous_.resize(bones);
                evaluate_layered_pose(mesh, std::span(layers), ragdoll_previous_,
                                      part->animation_locals, part->animation_touched);
                previous = ragdoll_previous_;
            }
        }
        std::span<const Matrix> reference;
        if (!ragdolls_->knows(&mesh)) {
            // Joint axes and body sizes come from the model's own standing pose.
            const auto* legs = loaded_animation(e.model, "leg/still");
            const auto* torso = loaded_animation(e.model, "common/motionless");
            if (legs && torso) {
                const PoseEvaluator lower(mesh, legs), upper(mesh, torso);
                std::array<AnimationLayer, 6> layers{};
                layers[0] = {&lower, 0, 1, false, 1};
                layers[2] = {&upper, 0, 1, false, 1};
                std::vector<BoneFrame> locals(bones);
                std::vector<std::uint8_t> touched(bones);
                ragdoll_reference_.resize(bones);
                evaluate_layered_pose(mesh, std::span(layers), ragdoll_reference_, locals, touched);
                reference = ragdoll_reference_;
            }
        }
        RagdollSpawn spawn;
        spawn.owner = e.handle;
        spawn.mesh = &mesh;
        spawn.reference = reference;
        spawn.pose = part->pose;
        spawn.previous = previous;
        spawn.interval = previous.empty() ? 0 : interval;
        spawn.world = actors_.frame(e.handle, 1);
        if (const auto* actor = actors_.find(e.handle)) spawn.standing = actor->position;
        if (!ragdolls_->spawn(spawn)) return false;
    } catch (const std::exception& error) {
        warn("Ragdoll refused for ", e.name + ": " + error.what());
        return false;
    }
    ragdoll.part = static_cast<std::size_t>(part - e.model.parts.begin());
    ragdoll.pose.assign(part->pose.begin(), part->pose.end());
    ragdoll.world = ragdoll.start_world = actors_.frame(e.handle, 1);
    if (const auto* actor = actors_.find(e.handle)) ragdoll.owner = ragdoll.start_owner = actor->orientation;
    ragdoll.state = State::active;
    return true;
}

void Game::collect_ragdoll_props() {
    ragdoll_props_.clear();
    // The boxes the mover collides with: visible simple objects, root parts, mask 0x200.
    for (const auto& e : entities_) {
        if (!e.alive || e.kind != 0 || !e.visible || !e.model.visible) continue;
        const std::size_t count = std::min<std::size_t>(e.model.parts.size(), 256);
        for (std::size_t i = 0; i != count; ++i) {
            const auto& part = e.model.parts[i];
            if (!part.mesh || !(part.trace_mask & 0x200u)) continue;
            ragdoll_props_.push_back({(std::uint64_t(e.handle) << 8) | i, e.orientation, part.collision_bounds});
        }
    }
}

void Game::update_ragdolls() {
    if (!ragdolls_) return;
    using State = Entity::Ragdoll::State;
    bool active = false;
    // A new body must see the props it starts inside (they stay passable for it, see
    // RagdollWorld::spawn). Props are otherwise only kept while a body is simulated.
    const bool spawning = std::any_of(entities_.begin(), entities_.end(), [&](const Entity& e) {
        const auto* actor = e.kind == 1 && e.alive && e.ragdoll.state == State::none ? actors_.find(e.handle) : nullptr;
        return actor && actor->combat_state == 5;
    });
    if (spawning) {
        collect_ragdoll_props();
        ragdolls_->set_props(ragdoll_props_);
    }
    for (auto& e : entities_) {
        if (e.kind != 1) continue;
        auto& ragdoll = e.ragdoll;
        if (ragdoll.state == State::declined) continue;
        const auto* actor = e.alive ? actors_.find(e.handle) : nullptr;
        // 00414fa0 sets state 5 when the dying clip has reached its end.
        const bool corpse = actor && actor->combat_state == 5;
        if (ragdoll.state == State::active) {
            const bool same = ragdoll.part < e.model.parts.size() &&
                              e.model.parts[ragdoll.part].pose.size() == ragdoll.pose.size();
            if (!corpse) drop_ragdoll(e.handle, false);
            else if (!same) drop_ragdoll(e.handle, true);
        } else if (corpse) start_ragdoll(e, handoff_seconds);
        active |= ragdoll.state == State::active;
    }
    if (ragdolls_->due(game_tick_) && ragdolls_->needs_props()) {
        collect_ragdoll_props();
        ragdolls_->set_props(ragdoll_props_);
    }
    ragdolls_->advance(game_tick_);
    if (!active) return;
    for (auto& e : entities_) {
        auto& ragdoll = e.ragdoll;
        if (ragdoll.state != State::active) continue;
        Vec3 travel{};
        if (!ragdolls_->pose(e.handle, ragdoll.start_world, ragdoll.pose, ragdoll.world, travel)) {
            drop_ragdoll(e.handle, true);
            continue;
        }
        // Culling and light-grid lookups follow the body from where they were at the hand-off.
        ragdoll.owner = ragdoll.start_owner;
        ragdoll.owner[12] += travel.x; ragdoll.owner[13] += travel.y; ragdoll.owner[14] += travel.z;
    }
}

void Game::restore_ragdolls() {
    // Ragdoll state is not saved. Corpses of a loaded game fall again from
    // the final dying pose and are simulated to rest before the first frame,
    // so the same save always shows the same bodies.
    begin_ragdolls();
    if (!ragdolls_) return;
    using State = Entity::Ragdoll::State;
    const bool corpses = std::any_of(entities_.begin(), entities_.end(), [&](const Entity& e) {
        const auto* actor = e.kind == 1 && e.alive ? actors_.find(e.handle) : nullptr;
        return actor && actor->combat_state == 5;
    });
    if (!corpses) return;
    collect_ragdoll_props(); // Before spawning: props a body starts inside stay passable for it.
    ragdolls_->set_props(ragdoll_props_);
    bool any = false;
    for (auto& e : entities_) {
        if (e.kind != 1 || !e.alive) continue;
        const auto* actor = actors_.find(e.handle);
        if (actor && actor->combat_state == 5) any |= start_ragdoll(e, 0);
    }
    if (!any) return;
    ragdolls_->settle();
    for (auto& e : entities_) {
        auto& ragdoll = e.ragdoll;
        if (ragdoll.state != State::active) continue;
        Vec3 travel{};
        if (!ragdolls_->pose(e.handle, ragdoll.start_world, ragdoll.pose, ragdoll.world, travel)) {
            drop_ragdoll(e.handle, true);
            continue;
        }
        ragdoll.owner = ragdoll.start_owner;
        ragdoll.owner[12] += travel.x; ragdoll.owner[13] += travel.y; ragdoll.owner[14] += travel.z;
    }
}

} // namespace pusu
