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
    // The standing hull relative to `standing`. Empty: only its centre is known.
    Bounds hull{};
    // Starts the moment the actor dies, while its dying clip plays: joint motors
    // follow the clip (see RagdollDriver) and fade out by its end, when release()
    // makes the body limp. `pose` is the clip's first frame and is never lifted.
    bool powered{};
};

// Supplies the dying clip of powered corpses, once per physics step.
class RagdollDriver {
public:
    // `time_ms` is the game time the step reaches. Writes the clip's pose there
    // (model space, mesh bone order), its model-to-world transform and how far the
    // clip has played, from 0 to 1. False keeps the previous target.
    virtual bool target(std::uint32_t owner, double time_ms, std::span<Matrix> pose, Matrix& world, float& progress) = 0;
protected:
    ~RagdollDriver() = default;
};

struct RagdollStats {
    unsigned corpses{}, simulated{}, awake{}, powered{}, bodies{}, props{}, level_hulls{};
    std::uint64_t steps{};
    double level_build_ms{}, last_step_ms{}, worst_step_ms{};
};

class RagdollWorld {
public:
    static constexpr unsigned steps_per_second = 60;
    // Simulated at once; the oldest resting one is put to rest. Dying (powered)
    // bodies count too and are never put to rest; at most this many are powered.
    static constexpr unsigned max_awake = 8;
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
    // True when another powered corpse may start.
    bool can_power() const noexcept;
    bool powered(std::uint32_t owner) const noexcept;
    // The dying clip has ended: the motors let go and the body is a plain ragdoll.
    void release(std::uint32_t owner);
    // True while a corpse can still collide with props.
    bool needs_props() const noexcept;
    void set_props(std::span<const RagdollProp> props);
    // Fixed 1/60 s steps on the game clock; returns the number of steps run.
    // `driver` gives powered corpses their clip pose at each step.
    unsigned advance(std::uint32_t tick_ms, RagdollDriver* driver = nullptr);
    // True when advance(tick_ms) would cross a step boundary.
    bool due(std::uint32_t tick_ms) const noexcept;
    // Simulates every corpse to rest at once (after loading a save).
    void settle();
    // Writes the drawn bones relative to `draw_world`, which is `actor_world`
    // moved by `travel`, the distance the pelvis has gone since the hand-off.
    bool pose(std::uint32_t owner, const Matrix& actor_world, std::span<Matrix> model_pose,
              Matrix& draw_world, Vec3& travel);
    // A bullet along origin + direction * distance. `impulse` is in kg m/s, given
    // to the part it passes through at the point it enters. A dying body also
    // goes weak around that part for a moment, so the hit shows in the clip.
    bool shot(Vec3 origin, Vec3 direction, float distance, float impulse);
    // Pushes every simulated corpse inside the radius; `speed` in metres per second at the centre.
    // Dying bodies stagger: their motors weaken for a moment.
    void blast(Vec3 center, float radius, float speed);
    RagdollStats stats() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace pusu
