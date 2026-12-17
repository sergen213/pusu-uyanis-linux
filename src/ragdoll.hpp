#pragma once

#include "assets.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace pusu {

// Corpse ragdolls. Purely visual: nothing here feeds the actor, script, trigger,
// pickup or save state. All positions and matrices are in game world units; the
// physics library and its types stay inside ragdoll.cpp.

// One solid box of a prop or door. `id` must stay the same for the same box.
struct RagdollProp {
    std::uint64_t id{};
    Matrix world{};
    Bounds bounds{};
};

struct RagdollSpawn {
    std::uint32_t owner{};
    const Mesh* mesh{};
    // Model-space global bone matrices in mesh bone order.
    // `reference` is the standing pose that defines joint axes and body sizes;
    // empty selects the bind pose. `previous` is the pose `interval` seconds
    // before `pose` and gives each body its starting velocity.
    std::span<const Matrix> reference, pose, previous;
    float interval{};
    Matrix world{}; // Rigid model-to-world transform of both poses.
    // Centre of the actor's standing hull: a place the game knows to be free.
    std::optional<Vec3> standing;
};

struct RagdollStats {
    unsigned corpses{}, simulated{}, awake{}, bodies{}, props{}, level_hulls{};
    std::uint64_t steps{};
    double level_build_ms{}, last_step_ms{}, worst_step_ms{};
};

class RagdollWorld {
public:
    static constexpr unsigned steps_per_second = 60;
    static constexpr unsigned max_awake = 8;       // Simulated at once; the oldest is put to rest.
    static constexpr unsigned max_simulated = 40;  // Kept in the simulation; older ones keep their pose.
    static constexpr unsigned max_awake_steps = 12 * steps_per_second;

    RagdollWorld();
    ~RagdollWorld();
    RagdollWorld(const RagdollWorld&) = delete;
    RagdollWorld& operator=(const RagdollWorld&) = delete;

    // Starts building the static collision of the listed brushes on a worker
    // thread and returns at once. The level may be destroyed afterwards.
    void load_level(const Level& level, std::span<const std::uint32_t> solid_brushes);
    // True once a ragdoll for this mesh has been built (no reference pose needed).
    bool knows(const Mesh* mesh) const noexcept;
    bool spawn(const RagdollSpawn& request);
    void remove(std::uint32_t owner);
    bool contains(std::uint32_t owner) const noexcept;
    // True while a corpse can still collide with props.
    bool needs_props() const noexcept;
    void set_props(std::span<const RagdollProp> props);
    // Fixed 1/60 s steps on the game clock; returns the number of steps run.
    unsigned advance(std::uint32_t tick_ms);
    // True when advance(tick_ms) would cross a step boundary.
    bool due(std::uint32_t tick_ms) const noexcept;
    // Simulates every corpse to rest at once (after loading a save).
    void settle();
    // Writes the drawn bones relative to `draw_world`, which is `actor_world`
    // moved by `travel`, the distance the pelvis has gone since the hand-off.
    bool pose(std::uint32_t owner, const Matrix& actor_world, std::span<Matrix> model_pose,
              Matrix& draw_world, Vec3& travel);
    // A bullet along origin + direction * distance. `impulse` is in kg m/s.
    bool shot(Vec3 origin, Vec3 direction, float distance, float impulse);
    // Pushes every simulated corpse inside the radius; `speed` in metres per second at the centre.
    void blast(Vec3 center, float radius, float speed);
    RagdollStats stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace pusu
