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
// The killing round ends at the enemy's hit box; its body lies a little inside it.
constexpr float killing_round_reach = 48;

template <class Target> struct Driver final : RagdollDriver {
    Target target_of;
    explicit Driver(Target target) : target_of(std::move(target)) {}
    bool target(std::uint32_t owner, double time_ms, std::span<Matrix> pose, Matrix& world, float& progress) override {
        return target_of(owner, time_ms, pose, world, progress);
    }
};
}

// Corpse ragdolls are a native visual enhancement behind Settings::ragdolls.
// The original (004164d0, 00414fa0) freezes a body in the last dying frame.
// Game state is never written here: the actor, its animated Part::pose, its
// Model::world and everything saved stay exactly as without ragdolls.
//
// An enemy's body becomes physical the moment it dies (combat state 4, set by
// 004164d0). While the dying clip plays, joint motors pull the body towards the
// clip's pose and let go as it ends (RagdollWorld::State::drive), so rounds and
// blasts move the part they hit and the body falls onto the real ground. At
// state 5 (00414fa0: the clip has ended) the motors are off and it is a plain
// ragdoll. Bodies beyond RagdollWorld::max_awake dying at once wait for state 5.

void Game::begin_ragdolls() {
    ragdolls_.reset();
    parked_ragdolls_.reset(); // live settings hook
    ragdoll_props_.clear();
    ragdoll_shots_.clear();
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
    else if (ragdoll.state == Entity::Ragdoll::State::active && parked_ragdolls_) parked_ragdolls_->remove(handle); // live settings hook
    if (ragdoll.state == Entity::Ragdoll::State::none && !decline) return;
    ragdoll = {};
    if (decline) ragdoll.state = Entity::Ragdoll::State::declined;
}

// Two enemies stand high up on a post: bot_surlar_1_11 on a wall top in Surlar 1 and
// bot_surlar_2_3 on a scaffold in Surlar 2. Their on_dead scripts (surlar_1.pcs,
// surlar_2.pcs) hide the enemy and show `<name>_anim_demo`, which plays an authored fall
// from the post (anm_chr_dusen_adam, anm_chr_dusen_adam_surlar_2) and stays where it lands.
// The original's combat movement can walk such an enemy off its post: 0043ca40 moves an
// attacking bot (0043a4f0..0043a520) gated only by 0043b140 (position z != 0,
// DAT_00475654 = 0), not by its AI radius of 0, and neither the path step (0043b450,
// grounding 1000 units down through 0043a2f0) nor the mover (0041e230) stops at a drop.
// Killed elsewhere, its body vanishes and the demo falls from the empty post.
// With ragdolls on, the enemy's own body is drawn where it fell instead, and the demo is
// not drawn. Only drawing changes: the script still hides and shows both entities, the
// demo still plays its clip (and any sound in it) at the post, and everything saved is the
// same. It is decided from the state every frame, so a loaded save draws the same. Died
// on its post (within `substitute_distance` of the demo), the authored fall plays as before.
namespace {
constexpr std::string_view demo_suffix = "_anim_demo";
constexpr float substitute_distance = 150;
}
bool Game::ragdoll_visible(const Entity& e,bool visible) const {
    const auto substituted = [&](const Entity& body, const Entity& demo) {
        if (body.ragdoll.state != Entity::Ragdoll::State::active || body.visible || !demo.visible) return false;
        const auto* dead = actors_.find(body.handle);
        const auto* stand = actors_.find(demo.handle);
        return dead && stand && (dead->combat_state == 4 || dead->combat_state == 5) &&
               length(dead->position - stand->position) > substitute_distance;
    };
    const auto named = [&](std::string_view name) -> const Entity* {
        for (const auto& other : entities_)
            if (other.alive && other.kind == 1 && other.name == name) return &other;
        return nullptr;
    };
    if (e.kind != 1) return visible;
    if (!visible && e.ragdoll.state == Entity::Ragdoll::State::active) {
        if (const auto* demo = named(e.name + std::string(demo_suffix)); demo && substituted(e, *demo)) return true;
    } else if (visible && e.name.ends_with(demo_suffix)) {
        if (const auto* body = named(std::string_view(e.name).substr(0, e.name.size() - demo_suffix.size()));
            body && substituted(*body, e)) return false;
    }
    return visible;
}

bool Game::dying_target(std::uint32_t handle, double time_ms, std::span<Matrix> pose, Matrix& world, float& progress) {
    if (!handle || handle > entities_.size()) return false;
    auto& e = entities_[handle - 1];
    if (e.ragdoll.state != Entity::Ragdoll::State::active || e.ragdoll.part >= e.model.parts.size()) return false;
    auto& part = e.model.parts[e.ragdoll.part];
    const Mesh& mesh = *part.mesh;
    if (pose.size() != mesh.bones.size()) return false;
    // The clip as it stood at the step's time: physics steps fall between game updates.
    const double before = std::max(0.0, (static_cast<double>(game_tick_) - time_ms) * .001);
    std::array<AnimationLayer, 6> layers{};
    bool sampled = false;
    for (const auto& playback : character_playbacks_) {
        if (!playback.active || playback.entity != handle) continue;
        const auto channel = static_cast<std::size_t>(playback.channel);
        if (channel >= part.layer_evaluators.size() || !part.layer_evaluators[channel]) continue;
        const auto& clip = *part.layer_evaluators[channel];
        const float seconds = static_cast<float>(std::max(0.0, playback.elapsed - before));
        layers[channel] = {&clip, seconds, playback.blend, false, playback.animation_mode == 4 ? 4u : 1u};
        if (channel == 0 && clip.duration_seconds() > 0) progress = seconds / clip.duration_seconds();
        sampled = true;
    }
    if (!sampled) return false;
    ragdoll_locals_.resize(mesh.bones.size());
    ragdoll_touched_.resize(mesh.bones.size());
    evaluate_layered_pose(mesh, std::span(layers), pose, ragdoll_locals_, ragdoll_touched_);
    world = actors_.frame(handle, 1);
    return true;
}

bool Game::start_ragdoll(Entity& e, float interval, bool powered) {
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
        if (interval > 0) {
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
                ragdoll_locals_.resize(bones);
                ragdoll_touched_.resize(bones);
                evaluate_layered_pose(mesh, std::span(layers), ragdoll_previous_, ragdoll_locals_, ragdoll_touched_);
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
        if (const auto* actor = actors_.find(e.handle)) { spawn.standing = actor->position; spawn.hull = actor->hull; }
        spawn.powered = powered;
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
    // 0: alive or gone, 4: playing its dying clip (004164d0), 5: the clip has ended (00414fa0).
    const auto stage = [&](const Entity& e) {
        const auto* actor = e.kind == 1 && e.alive ? actors_.find(e.handle) : nullptr;
        if (!actor) return 0;
        if (actor->combat_state == 5) return 5;
        // The player's own death keeps its camera sequence on the animated body.
        return actor->combat_state == 4 && e.handle != player_ ? 4 : 0;
    };
    // A new body must see the props it starts inside (they stay passable for it, see
    // RagdollWorld::spawn). Props are otherwise only kept while a body is simulated.
    const bool spawning = std::any_of(entities_.begin(), entities_.end(), [&](const Entity& e) {
        const int now = e.ragdoll.state == State::none || e.ragdoll.state == State::waiting ? stage(e) : 0;
        return now == 5 || (now == 4 && e.ragdoll.state == State::none);
    });
    if (spawning) {
        collect_ragdoll_props();
        ragdolls_->set_props(ragdoll_props_);
    }
    bool active = false, started = false;
    for (auto& e : entities_) {
        if (e.kind != 1) continue;
        auto& ragdoll = e.ragdoll;
        if (ragdoll.state == State::declined) continue;
        const int now = stage(e);
        if (ragdoll.state == State::active) {
            const bool same = ragdoll.part < e.model.parts.size() &&
                              e.model.parts[ragdoll.part].pose.size() == ragdoll.pose.size();
            if (!now) drop_ragdoll(e.handle, false);
            else if (!same) drop_ragdoll(e.handle, true);
            else if (now == 5) ragdolls_->release(e.handle);
        } else if (now == 4 && ragdoll.state == State::none) {
            if (ragdolls_->can_power()) started |= start_ragdoll(e, 0, true);
            else ragdoll.state = State::waiting;
        } else if (now == 5) start_ragdoll(e, handoff_seconds, false);
        else if (!now) ragdoll.state = State::none;
        active |= ragdoll.state == State::active;
    }
    // The round that killed an enemy reached its hit box before the body existed.
    if (started)
        for (const auto& round : ragdoll_shots_)
            if (round.target && round.target <= entities_.size() && ragdolls_->powered(round.target))
                ragdolls_->shot(round.origin, round.direction, round.distance + killing_round_reach, round.impulse);
    ragdoll_shots_.clear();
    if (ragdolls_->due(game_tick_) && ragdolls_->needs_props()) {
        collect_ragdoll_props();
        ragdolls_->set_props(ragdoll_props_);
    }
    Driver clips([this](std::uint32_t owner, double time_ms, std::span<Matrix> pose, Matrix& world, float& progress) {
        return dying_target(owner, time_ms, pose, world, progress);
    });
    ragdolls_->advance(game_tick_, &clips);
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

// Live settings hook (src/live_settings.cpp, docs/IN_GAME_SETTINGS.md): switching off
// parks the world, so bodies lie still exactly where they are, at their last pose.
// Switching on resumes it (or builds it, if the level loaded with ragdolls off);
// bodies still in their dying clip fall as usual, and a body whose clip already
// ended keeps lying in its last frame instead of dropping from it.
void Game::switch_ragdolls(bool on) {
    using State = Entity::Ragdoll::State;
    if (!on) {
        if (ragdolls_) parked_ragdolls_ = std::move(ragdolls_);
        ragdoll_shots_.clear();
        return;
    }
    if (ragdolls_ || !level_ || !collision_) return;
    if (parked_ragdolls_) ragdolls_ = std::move(parked_ragdolls_);
    else {
        begin_ragdolls();
        if (!ragdolls_) return;
    }
    for (auto& e : entities_) {
        if (e.kind != 1 || (e.ragdoll.state != State::none && e.ragdoll.state != State::waiting)) continue;
        const auto* actor = e.alive ? actors_.find(e.handle) : nullptr;
        if (actor && actor->combat_state == 5) e.ragdoll.state = State::declined;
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
        if (actor && actor->combat_state == 5) any |= start_ragdoll(e, 0, false);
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
