// CPU-only check of the corpse ragdolls on a synthetic Biped and synthetic levels.
#include "ragdoll.hpp"
#include "scene_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pusu;

namespace {
void require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("ragdoll check failed: " + what);
}

Matrix translation(Vec3 p) {
    Matrix m = identity_matrix();
    m[12] = p.x; m[13] = p.y; m[14] = p.z;
    return m;
}
// Rotation about the model X axis: 90 degrees lays the standing figure on its back.
Matrix rotation_x(float degrees, Vec3 p) {
    const float r = degrees * 3.14159265f / 180, c = std::cos(r), s = std::sin(r);
    Matrix m = translation(p);
    m[5] = c; m[6] = s; m[9] = -s; m[10] = c;
    return m;
}
Vec3 origin(const Matrix& m) { return {m[12], m[13], m[14]}; }

// A standing figure with the game's bone names: up +Z, facing -Y, left +X.
Mesh biped(float girth) {
    struct Joint { const char* name; const char* parent; Vec3 at; Vec3 half; };
    std::vector<Joint> joints{
        {"Bip01", "", {0, 0, 0}, {}},
        {"Bip01 Pelvis", "Bip01", {0, 0, 0}, {8 * girth, 5 * girth, 5}},
        {"Bip01 Spine", "Bip01", {0, 0, 5.5f}, {8 * girth, 5 * girth, 6}},
        {"Bip01 Spine1", "Bip01 Spine", {0, 0, 18}, {9 * girth, 5.5f * girth, 6}},
        {"Bip01 Neck", "Bip01 Spine1", {0, 0, 30}, {}},
        {"Bip01 Head", "Bip01 Neck", {0, 0, 33}, {4, 5, 6}},
    };
    for (const float side : {1.0f, -1.0f}) {
        const std::string s = side > 0 ? "L" : "R";
        static std::deque<std::string> names; // Stable storage for the borrowed names.
        const auto name = [&](const char* part) { names.push_back("Bip01 " + s + " " + part); return names.back().c_str(); };
        const char* clavicle = name("Clavicle"); const char* upper = name("UpperArm"); const char* fore = name("Forearm");
        const char* hand = name("Hand"); const char* finger = name("Finger0"); const char* thigh = name("Thigh");
        const char* calf = name("Calf"); const char* foot = name("Foot"); const char* toe = name("Toe0");
        joints.push_back({clavicle, "Bip01 Neck", {2 * side, 0, 30}, {}});
        joints.push_back({upper, clavicle, {10 * side, 0, 28}, {3 * girth, 3 * girth, 7}});
        joints.push_back({fore, upper, {11 * side, -1, 14}, {2.5f, 2.5f, 6.5f}});
        joints.push_back({hand, fore, {12 * side, -3, 1}, {1.5f, 2, 3}});
        joints.push_back({finger, hand, {12 * side, -4, -5}, {}});
        joints.push_back({thigh, "Bip01 Pelvis", {4.8f * side, 0, 0}, {4 * girth, 4 * girth, 11}});
        joints.push_back({calf, thigh, {5 * side, -1, -22}, {3, 3, 12}});
        joints.push_back({foot, calf, {5 * side, 1, -47}, {2.5f, 5, 2}});
        joints.push_back({toe, foot, {5 * side, -6, -51}, {}});
    }
    Mesh mesh;
    mesh.version = "0300";
    for (const auto& joint : joints) {
        Bone bone;
        bone.name = joint.name;
        for (std::size_t i = 0; i != mesh.bones.size(); ++i)
            if (mesh.bones[i].name == joint.parent) bone.parent = static_cast<std::int32_t>(i);
        bone.global_bind = translation(joint.at);
        bone.inverse_bind = inverse_rigid(bone.global_bind);
        bone.local_bind = bone.parent < 0 ? bone.global_bind :
            multiply(mesh.bones[static_cast<std::size_t>(bone.parent)].inverse_bind, bone.global_bind);
        if (joint.half.x > 0) {
            // Skin: a box hanging below the joint for limbs, around it for the trunk and head.
            const bool limb = std::string(joint.name).find("Arm") != std::string::npos ||
                              std::string(joint.name).find("arm") != std::string::npos ||
                              std::string(joint.name).find("Thigh") != std::string::npos ||
                              std::string(joint.name).find("Calf") != std::string::npos ||
                              std::string(joint.name).find("Hand") != std::string::npos;
            const bool foot = std::string(joint.name).find("Foot") != std::string::npos;
            Vec3 centre = joint.at;
            if (limb) centre.z -= joint.half.z;
            else if (foot) { centre.y -= 3; centre.z -= 3; }
            else centre.z += joint.half.z * .6f;
            for (int corner = 0; corner != 8; ++corner) {
                bone.vertices.push_back(static_cast<std::uint32_t>(mesh.positions.size()));
                mesh.positions.push_back({centre.x + (corner & 1 ? joint.half.x : -joint.half.x),
                                          centre.y + (corner & 2 ? joint.half.y : -joint.half.y),
                                          centre.z + (corner & 4 ? joint.half.z : -joint.half.z)});
                mesh.normals.push_back({0, 0, 1});
                mesh.texcoords.push_back({});
            }
        }
        mesh.bones.push_back(std::move(bone));
    }
    mesh.vertex_bones.assign(mesh.positions.size(), -1);
    for (std::size_t j = 0; j != mesh.bones.size(); ++j)
        for (const auto v : mesh.bones[j].vertices) mesh.vertex_bones[v] = static_cast<std::int32_t>(j);
    return mesh;
}
std::vector<Matrix> bind_pose(const Mesh& mesh) {
    std::vector<Matrix> pose;
    for (const auto& bone : mesh.bones) pose.push_back(bone.global_bind);
    return pose;
}
int bone(const Mesh& mesh, const char* name) {
    for (std::size_t i = 0; i != mesh.bones.size(); ++i) if (mesh.bones[i].name == name) return static_cast<int>(i);
    throw std::logic_error(name);
}

struct Build {
    Level level;
    std::vector<std::uint32_t> solid;
    void brush(std::initializer_list<Plane> planes, std::uint32_t shader = 0) {
        Brush b;
        b.shader = shader;
        b.first_side = static_cast<std::uint32_t>(level.brush_sides.size());
        for (const auto& plane : planes) {
            level.brush_sides.push_back({static_cast<std::uint32_t>(level.planes.size()), 0});
            level.planes.push_back(plane);
            ++b.side_count;
        }
        solid.push_back(static_cast<std::uint32_t>(level.brushes.size()));
        level.brushes.push_back(b);
    }
    void box(Vec3 low, Vec3 high) {
        brush({{{1, 0, 0}, high.x}, {{-1, 0, 0}, -low.x}, {{0, 1, 0}, high.y}, {{0, -1, 0}, -low.y},
               {{0, 0, 1}, high.z}, {{0, 0, -1}, -low.z}});
    }
};

struct Run {
    std::unique_ptr<RagdollWorld> world = std::make_unique<RagdollWorld>();
    std::uint32_t tick = 1000;
    RagdollDriver* driver{};
    explicit Run(const Build& build) { world->load_level(build.level, build.solid); }
    void simulate(unsigned milliseconds, unsigned frame = 16) {
        for (unsigned elapsed = 0; elapsed < milliseconds; elapsed += frame) { tick += frame; world->advance(tick, driver); }
    }
    // World-space bone matrices as the renderers would draw them.
    std::vector<Matrix> drawn(std::uint32_t owner, const Matrix& start, std::size_t bones, Vec3* travel = nullptr) {
        std::vector<Matrix> pose(bones);
        Matrix draw{};
        Vec3 moved{};
        require(world->pose(owner, start, pose, draw, moved), "pose of a live corpse");
        for (auto& m : pose) {
            m = multiply(draw, m);
            for (const float v : m) require(std::isfinite(v), "finite bone matrix");
        }
        if (travel) *travel = moved;
        return pose;
    }
};

// Signed bend of a knee or elbow about the upper bone's X axis, which is the
// figure's left in the synthetic rig. Positive folds a shin backwards.
float hinge_angle(const std::vector<Matrix>& pose, const Mesh& mesh, const char* a, const char* b, const char* c) {
    const Vec3 upper = normalized(origin(pose[bone(mesh, b)]) - origin(pose[bone(mesh, a)]));
    const Vec3 lower = normalized(origin(pose[bone(mesh, c)]) - origin(pose[bone(mesh, b)]));
    const auto& frame = pose[bone(mesh, a)];
    const Vec3 axis = normalized(Vec3{frame[0], frame[1], frame[2]});
    return std::atan2(dot(cross(upper, lower), axis), dot(upper, lower)) * 180 / 3.14159265f;
}
float lowest(const std::vector<Matrix>& pose) {
    float z = 1e9f;
    for (const auto& m : pose) z = std::min(z, m[14]);
    return z;
}
void lengths_hold(const std::vector<Matrix>& pose, const Mesh& mesh, const char* what) {
    for (std::size_t j = 0; j != mesh.bones.size(); ++j) {
        const auto parent = mesh.bones[j].parent;
        if (parent < 0) continue;
        const float rest = length(origin(mesh.bones[j].global_bind) - origin(mesh.bones[static_cast<std::size_t>(parent)].global_bind));
        const float now = length(origin(pose[j]) - origin(pose[static_cast<std::size_t>(parent)]));
        require(std::abs(now - rest) < 2.5f, std::string(what) + ": bone " + mesh.bones[j].name + " stretched by " +
                                             std::to_string(now - rest));
    }
}
// Turn about the model Y axis through `pivot`: positive tips the head towards +X.
Matrix rotation_y(float degrees, Vec3 pivot) {
    const float r = degrees * 3.14159265f / 180, c = std::cos(r), s = std::sin(r);
    Matrix turn = identity_matrix();
    turn[0] = c; turn[2] = -s; turn[8] = s; turn[10] = c;
    return multiply(translation(pivot), multiply(turn, translation({-pivot.x, -pivot.y, -pivot.z})));
}
// A dying clip authored for flat ground: the standing figure topples forwards
// (+X) about its feet over 1.2 s and lies still until the clip ends at 2.5 s.
struct ToppleClip final : RagdollDriver {
    const std::vector<Matrix>& standing;
    Matrix world;
    double start_ms;
    static constexpr double seconds = 2.5;
    ToppleClip(const std::vector<Matrix>& pose, const Matrix& at, double start) : standing(pose), world(at), start_ms(start) {}
    Matrix frame(double time_ms) const {
        const float t = std::clamp(static_cast<float>((time_ms - start_ms) / 1200), 0.0f, 1.0f);
        return rotation_y(88 * t * t * (3 - 2 * t), {0, 0, -49});
    }
    bool target(std::uint32_t, double time_ms, std::span<Matrix> pose, Matrix& out, float& progress) override {
        const Matrix turn = frame(time_ms);
        for (std::size_t j = 0; j != pose.size(); ++j) pose[j] = multiply(turn, standing[j]);
        out = world;
        progress = static_cast<float>(std::clamp((time_ms - start_ms) / (seconds * 1000), 0.0, 1.0));
        return true;
    }
};
RagdollSpawn request(std::uint32_t owner, const Mesh& mesh, const std::vector<Matrix>& pose, const Matrix& world) {
    RagdollSpawn spawn;
    spawn.owner = owner; spawn.mesh = &mesh; spawn.reference = pose; spawn.pose = pose; spawn.world = world;
    spawn.standing = Vec3{world[12], world[13], world[14] + 47}; // Where the figure stood before it fell.
    return spawn;
}
}

int main() try {
    const Mesh mesh = biped(1);
    const Mesh heavy = biped(1.45f);
    const auto standing = bind_pose(mesh);
    const std::size_t bones = mesh.bones.size();
    const int pelvis = bone(mesh, "Bip01 Pelvis");

    Build flat;
    flat.box({-3000, -3000, -120}, {3000, 3000, -56});

    // 1. A standing body collapses, stays put, keeps its limbs and bends knees and elbows one way.
    {
        Run run(flat);
        const Matrix start = identity_matrix();
        require(run.world->spawn(request(7, mesh, standing, start)), "standing spawn");
        require(run.world->contains(7) && run.world->knows(&mesh), "corpse registered");
        const auto first = run.drawn(7, start, bones);
        for (std::size_t j = 0; j != bones; ++j)
            for (unsigned k = 0; k != 16; ++k)
                require(std::abs(first[j][k] - standing[j][k]) < 1e-3f, "hand-off pose equals the animated pose");
        float worst_knee = 0, worst_elbow = 0, least_knee = 0, least_elbow = 0;
        for (unsigned frame = 0; frame != 750 && run.world->stats().awake; ++frame) {
            run.simulate(16);
            const auto pose = run.drawn(7, start, bones);
            lengths_hold(pose, mesh, "collapse");
            require(lowest(pose) > -62, "no bone below the floor");
            for (const char* side : {"L", "R"}) {
                const std::string p = std::string("Bip01 ") + side + " ";
                const float knee = hinge_angle(pose, mesh, (p + "Thigh").c_str(), (p + "Calf").c_str(), (p + "Foot").c_str());
                // An elbow lifts the forearm forwards, the opposite turn about the same axis.
                const float elbow = -hinge_angle(pose, mesh, (p + "UpperArm").c_str(), (p + "Forearm").c_str(), (p + "Hand").c_str());
                worst_knee = std::max(worst_knee, knee); least_knee = std::min(least_knee, knee);
                worst_elbow = std::max(worst_elbow, elbow); least_elbow = std::min(least_elbow, elbow);
            }
        }
        const auto stats = run.world->stats();
        require(stats.awake == 0, "collapsed body falls asleep");
        Vec3 travel{};
        const auto rest = run.drawn(7, start, bones, &travel);
        require(rest[pelvis][14] < -30 && rest[pelvis][14] > -56, "pelvis rests on the floor, at " + std::to_string(rest[pelvis][14]));
        require(std::hypot(travel.x, travel.y) < 70, "collapsed body stays near its feet");
        // The whole trunk lands on the folded knees here, the hardest case for a joint
        // limit (140 degrees): allow the impact some give, and none the wrong way.
        require(worst_knee < 168 && worst_elbow < 160 && least_knee > -14 && least_elbow > -14,
                "knees and elbows bend one way only: knee " + std::to_string(least_knee) + ".." + std::to_string(worst_knee) +
                ", elbow " + std::to_string(least_elbow) + ".." + std::to_string(worst_elbow));
        for (const char* side : {"L", "R"}) {
            const std::string p = std::string("Bip01 ") + side + " ";
            const float knee = hinge_angle(rest, mesh, (p + "Thigh").c_str(), (p + "Calf").c_str(), (p + "Foot").c_str());
            require(knee > -6 && knee < 150, "resting knee inside its range, at " + std::to_string(knee));
        }
        std::printf("collapse: asleep after %llu steps, pelvis z %.1f, travel %.1f, knee max %.0f, elbow max %.0f, step %.3f ms worst %.3f ms, level %u hulls %.2f ms\n",
                    static_cast<unsigned long long>(stats.steps), rest[pelvis][14], std::hypot(travel.x, travel.y), worst_knee, worst_elbow,
                    stats.last_step_ms, stats.worst_step_ms, stats.level_hulls, stats.level_build_ms);
        // A resting corpse costs no simulation.
        const auto before = run.world->stats().steps;
        run.simulate(1000);
        require(run.world->stats().steps == before, "sleeping world does not step");
        // A shot wakes and pushes it; a miss does nothing.
        const Vec3 target = origin(rest[pelvis]);
        require(!run.world->shot({target.x, target.y, target.z + 400}, {1, 0, 0}, 5000, 30), "missed shot");
        require(run.world->shot({target.x + 300, target.y, target.z + 2}, {-1, 0, 0}, 5000, 40), "shot hits the corpse");
        require(run.world->stats().awake == 1, "shot wakes the corpse");
        require(!run.world->shot({target.x + 300, target.y, target.z + 2}, {-1, 0, 0}, 100, 40), "shot stopped short by the world hit");
        run.simulate(400);
        Vec3 pushed{};
        run.drawn(7, start, bones, &pushed);
        require(pushed.x < travel.x - .5f, "shot pushes the body along the bullet");
        run.simulate(12000);
        require(run.world->stats().awake == 0, "shot body settles again");
        const auto settled = run.drawn(7, start, bones);
        const Vec3 under = origin(settled[pelvis]);
        run.world->blast({under.x, under.y, under.z - 30}, 300, 5);
        require(run.world->stats().awake == 1, "blast wakes the corpse");
        float highest = -1e9f;
        for (unsigned frame = 0; frame != 20; ++frame) {
            run.simulate(16);
            highest = std::max(highest, run.drawn(7, start, bones)[pelvis][14]);
        }
        require(highest > under.z + 5, "blast from below lifts the body, by " + std::to_string(highest - under.z));
        run.world->remove(7);
        std::vector<Matrix> unused(bones);
        Matrix draw{}; Vec3 moved{};
        require(!run.world->contains(7) && !run.world->pose(7, start, unused, draw, moved), "removed corpse");
    }

    // 2. A body lying on flat ground (the end of a dying clip) settles gently where it is.
    const Matrix lying = rotation_x(90, {0, 0, -47});
    std::vector<Matrix> flat_rest;
    {
        Run run(flat);
        require(run.world->spawn(request(1, mesh, standing, lying)), "lying spawn");
        run.simulate(10000);
        require(run.world->stats().awake == 0, "lying body falls asleep");
        Vec3 travel{};
        flat_rest = run.drawn(1, lying, bones, &travel);
        lengths_hold(flat_rest, mesh, "lying");
        require(length(travel) < 14, "lying body stays where the animation left it, moved " + std::to_string(length(travel)));
        require(lowest(flat_rest) > -60, "lying body above the floor");
        std::printf("lying: pelvis travel %.2f units, asleep after %llu steps\n", length(travel),
                    static_cast<unsigned long long>(run.world->stats().steps));
    }
    // 3. The same run at 240 updates per second and after settle() gives the same pose.
    {
        Run fast(flat);
        require(fast.world->spawn(request(1, mesh, standing, lying)), "lying spawn at 240 Hz");
        for (unsigned elapsed = 0; elapsed < 10000; elapsed += 4) { fast.tick += 4; fast.world->advance(fast.tick); }
        const auto pose = fast.drawn(1, lying, bones);
        require(std::memcmp(pose.data(), flat_rest.data(), bones * sizeof(Matrix)) == 0, "60 and 240 updates per second match bit for bit");
        Run loaded(flat), again(flat);
        for (Run* run : {&loaded, &again}) {
            require(run->world->spawn(request(1, mesh, standing, lying)), "restored spawn");
            run->world->settle();
            require(run->world->stats().awake == 0, "settled on load");
        }
        const auto a = loaded.drawn(1, lying, bones), b = again.drawn(1, lying, bones);
        require(std::memcmp(a.data(), b.data(), bones * sizeof(Matrix)) == 0, "loading a save settles the same way every time");
    }

    // A room wrapped in one big brush with a solid shader, as some maps have: the game only
    // stops what enters a brush, so a body that died inside it lies on the floor as in the open.
    {
        Build room = flat;
        room.box({-2500, -2500, -300}, {2500, 2500, 900});
        Run run(room);
        require(run.world->spawn(request(1, mesh, standing, lying)), "spawn inside a volume brush");
        run.simulate(10000);
        require(run.world->stats().awake == 0, "body inside a volume brush falls asleep");
        Vec3 travel{};
        const auto pose = run.drawn(1, lying, bones, &travel);
        require(length(travel) < 14 && lowest(pose) > -60 && pose[pelvis][14] < -40,
                "volume brush does not squeeze the body, moved " + std::to_string(length(travel)));
    }

    // 4. Stairs: a body left hovering over a descending flight ends up lower down and at rest.
    {
        Build stairs;
        stairs.box({-600, -300, -120}, {0, 300, -56});              // Landing.
        for (int step = 0; step != 14; ++step)                       // 31 degree flight.
            stairs.box({20.0f * step, -300, -400}, {20.0f * (step + 1), 300, -68.0f - 12 * step});
        stairs.box({280, -300, -400}, {1500, 300, -236});            // Ground at the bottom.
        // On its back, head downstairs, level with the landing as a dying clip leaves it.
        Matrix start = rotation_x(90, {0, 0, -47});
        // Turn the figure so its head points along +X: yaw 90 degrees about Z.
        Matrix yaw = identity_matrix();
        yaw[0] = 0; yaw[1] = 1; yaw[4] = -1; yaw[5] = 0;
        start = multiply(yaw, start);
        start[12] = 110; start[13] = 0; start[14] = -47; // The whole body hangs over the flight.
        Run run(stairs);
        require(run.world->spawn(request(3, mesh, standing, start)), "stairs spawn");
        float lowest_seen = 1e9f;
        for (unsigned frame = 0; frame != 800 && run.world->stats().awake; ++frame) {
            run.simulate(16);
            const auto pose = run.drawn(3, start, bones);
            lengths_hold(pose, mesh, "stairs");
            lowest_seen = std::min(lowest_seen, lowest(pose));
        }
        require(run.world->stats().awake == 0, "body on stairs comes to rest");
        Vec3 travel{};
        const auto rest = run.drawn(3, start, bones, &travel);
        require(travel.z < -40 && travel.x > 2, "body over the stairs came down onto them, moved " +
                std::to_string(travel.x) + " " + std::to_string(travel.z));
        require(lowest_seen > -245, "body never fell through the stairs or the ground");
        std::printf("stairs: pelvis moved (%.1f %.1f %.1f), asleep after %llu steps\n", travel.x, travel.y, travel.z,
                    static_cast<unsigned long long>(run.world->stats().steps));

        // 4b. The same flight under an invisible ramp for the player (shader without the solid
        //     contents bit, as the maps' clip and shd_invisible_* brushes): the body falls onto
        //     the real steps, so parts of it lie in the treads below the ramp's surface.
        //     A solid ramp (a drawn one) keeps every part above it.
        const auto deepest_under_ramp = [&](std::uint32_t shader) {
            Build covered = stairs;
            covered.level.shaders = {{"solid", 0, 1}, {"textures/3te_floor_flat/shd_invisible_concrete", 0, 0x28010000}};
            const float n = std::sqrt(1 + .36f);
            covered.brush({{{.6f / n, 0, 1 / n}, -56 / n}, {{-1, 0, 0}, 0}, {{1, 0, 0}, 280}, {{0, 1, 0}, 300}, {{0, -1, 0}, 300},
                           {{0, 0, -1}, 400}}, shader);
            Run under(covered);
            require(under.world->spawn(request(3, mesh, standing, start)), "covered stairs spawn");
            under.simulate(12000);
            require(under.world->stats().awake == 0, "body on covered stairs comes to rest");
            float deepest = 1e9f;
            for (const auto& m : under.drawn(3, start, bones))
                if (m[12] > 0 && m[12] < 280) deepest = std::min(deepest, m[14] - (-56 - .6f * m[12]));
            return deepest;
        };
        const float invisible = deepest_under_ramp(1), drawn = deepest_under_ramp(0);
        require(invisible < drawn - 4, "body lies on the steps under an invisible ramp, deepest bone " + std::to_string(invisible) +
                " units from it (on a drawn ramp " + std::to_string(drawn) + ")");
        std::printf("covered stairs: deepest bone %.1f units from an invisible ramp, %.1f from a drawn one\n", invisible, drawn);
    }
    // 5. A steep slope: the body slides to the bottom instead of sticking to it.
    {
        Build slope;
        const float c = std::cos(50 * 3.14159265f / 180), s = std::sin(50 * 3.14159265f / 180);
        // Surface through the origin falling towards +X at 50 degrees.
        slope.brush({{{s, 0, c}, 0}, {{-1, 0, 0}, 50}, {{1, 0, 0}, 400}, {{0, 1, 0}, 300}, {{0, -1, 0}, 300}, {{0, 0, -1}, 600}});
        slope.box({300, -300, -700}, {2000, 300, -420});
        Matrix start = rotation_x(90, {60, 0, -60});
        Run run(slope);
        require(run.world->spawn(request(4, heavy, bind_pose(heavy), start)), "slope spawn");
        run.simulate(12500);
        Vec3 travel{};
        const auto rest = run.drawn(4, start, heavy.bones.size(), &travel);
        require(run.world->stats().awake == 0, "body below the slope comes to rest");
        require(travel.x > 150 && travel.z < -200, "body slid down the steep slope, moved " + std::to_string(travel.x) + " " + std::to_string(travel.z));
        require(lowest(rest) > -425, "body rests on the ground below the slope");
        std::printf("slope: pelvis moved (%.1f %.1f %.1f)\n", travel.x, travel.y, travel.z);
    }
    // 6. Props: a box that is not part of the level holds a body, and removing it drops the body.
    {
        Build pit;
        pit.box({-3000, -3000, -900}, {3000, 3000, -500});
        Run run(pit);
        const RagdollProp table{42, identity_matrix(), {{-200, -200, -70}, {200, 200, -56}}};
        run.world->set_props({&table, 1});
        require(run.world->spawn(request(5, mesh, standing, lying)), "prop spawn");
        require(run.world->needs_props(), "simulated corpse wants props");
        run.simulate(6000);
        Vec3 travel{};
        run.drawn(5, lying, bones, &travel);
        require(travel.z > -12, "prop holds the body");
        run.world->set_props({});
        require(run.world->shot({0, 0, 400}, {0, 0, -1}, 2000, 5), "wake over the removed prop");
        run.simulate(6000);
        run.drawn(5, lying, bones, &travel);
        require(travel.z < -350, "body falls once the prop is gone");
    }
    // 7. Limits: at most max_awake bodies simulate at once and an unsupported skeleton is refused.
    {
        Run run(flat);
        for (std::uint32_t i = 0; i != RagdollWorld::max_awake + 4; ++i)
            require(run.world->spawn(request(100 + i, mesh, standing, translation({-900.0f + 150 * i, 0, 0}))), "crowd spawn");
        run.simulate(64);
        require(run.world->stats().awake <= RagdollWorld::max_awake, "awake corpses are capped");
        require(run.world->stats().corpses == RagdollWorld::max_awake + 4, "every corpse keeps a pose");
        run.simulate(14000);
        require(run.world->stats().awake == 0, "crowd settles");
        Mesh stick;
        stick.bones.resize(3);
        stick.bones[0].name = "a"; stick.bones[1].name = "b"; stick.bones[2].name = "c";
        for (auto& b : stick.bones) b.global_bind = b.local_bind = b.inverse_bind = identity_matrix();
        require(!run.world->spawn(request(900, stick, bind_pose(stick), identity_matrix())), "unsupported skeleton is refused");
        require(!run.world->contains(900), "refused corpse is not kept");
    }

    // 8. A dying body: joint motors follow the clip from its first frame and let go as it ends.
    {
        Run run(flat);
        const Matrix start = identity_matrix();
        ToppleClip clip(standing, start, run.tick);
        run.driver = &clip;
        RagdollSpawn dying = request(20, mesh, standing, start);
        dying.standing = Vec3{0, 0, -5};
        dying.hull = {{-16, -16, -50}, {16, 16, 50}};
        dying.powered = true;
        require(run.world->spawn(dying) && run.world->powered(20), "powered spawn");
        const auto first = run.drawn(20, start, bones);
        require(std::memcmp(first.data(), standing.data(), bones * sizeof(Matrix)) == 0, "a dying body starts in the clip's pose");
        float worst = 0;
        for (unsigned frame = 0; frame != 45; ++frame) {
            run.simulate(16);
            const Vec3 want = transform_point(multiply(clip.frame(run.tick), standing[pelvis]), {});
            worst = std::max(worst, length(origin(run.drawn(20, start, bones)[pelvis]) - want));
        }
        require(worst < 12, "a dying body follows its clip while the motors are strong, off by " + std::to_string(worst));
        run.simulate(2000);
        require(run.world->stats().awake == 1, "a dying body never falls asleep");
        const auto before = run.drawn(20, start, bones);
        run.world->release(20);
        require(!run.world->powered(20), "released");
        run.simulate(16);
        const auto after = run.drawn(20, start, bones);
        float jump = 0;
        for (std::size_t j = 0; j != bones; ++j) jump = std::max(jump, length(origin(after[j]) - origin(before[j])));
        require(jump < 2, "the hand-off at the clip's end does not move the body, moved " + std::to_string(jump));
        run.simulate(12000);
        require(run.world->stats().awake == 0, "a released body comes to rest");
        const auto rest = run.drawn(20, start, bones);
        lengths_hold(rest, mesh, "dying");
        require(rest[pelvis][14] < -30 && rest[pelvis][14] > -56 && rest[pelvis][12] > 10,
                "the body lies on the floor where the clip toppled it, pelvis at " + std::to_string(rest[pelvis][12]) + " " +
                std::to_string(rest[pelvis][14]));
        std::printf("dying: off the clip by %.1f at most in 0.75 s, hand-off moved %.2f, step %.3f ms worst %.3f ms\n", worst, jump,
                    run.world->stats().last_step_ms, run.world->stats().worst_step_ms);
    }
    // 9. Steep ground: a body that dies on a 50 degree slope and topples downhill falls onto it and
    //    slides; it never rises, and nothing throws it into the air when its clip ends.
    {
        Build slope;
        const float c = std::cos(50 * 3.14159265f / 180), s = std::sin(50 * 3.14159265f / 180);
        slope.brush({{{s, 0, c}, 0}, {{-1, 0, 0}, 300}, {{1, 0, 0}, 600}, {{0, 1, 0}, 300}, {{0, -1, 0}, 300}, {{0, 0, -1}, 900}});
        slope.box({550, -300, -1100}, {2500, 300, -700});
        const float tangent = s / c;
        const auto surface = [&](float x) { return -x * tangent; };
        // Standing on the slope: the downhill foot touches it, the uphill one is a little inside, as the mover leaves them.
        const Matrix start = translation({0, 0, 51 - 5 * tangent});
        for (const bool powered : {true, false}) {
            Run run(slope);
            ToppleClip clip(standing, start, run.tick);
            run.driver = &clip;
            RagdollSpawn dying = request(21, mesh, standing, start);
            dying.standing = Vec3{0, 0, start[14] - 5};
            dying.hull = {{-16, -16, -50}, {16, 16, 50}};
            dying.powered = powered;
            std::vector<Matrix> ended(bones);
            if (!powered) {
                // Without power (eight bodies already dying) the body starts from the clip's last frame.
                for (std::size_t j = 0; j != bones; ++j) ended[j] = multiply(clip.frame(1e9), standing[j]);
                dying.pose = ended;
            }
            require(run.world->spawn(dying), "slope death");
            const float top = origin(run.drawn(21, start, bones)[pelvis]).z;
            float highest = -1e9f, fastest_up = 0, previous = top;
            Vec3 at_end{};
            for (unsigned frame = 0; frame != 60 * 8; ++frame) {
                if (powered && frame == 156) {
                    at_end = origin(run.drawn(21, start, bones)[pelvis]);
                    run.world->release(21);
                }
                run.simulate(16);
                const Vec3 p = origin(run.drawn(21, start, bones)[pelvis]);
                highest = std::max(highest, p.z);
                fastest_up = std::max(fastest_up, (p.z - previous) / .016f);
                previous = p.z;
            }
            require(highest < top + 3, std::string(powered ? "dying" : "late") + " body on a slope never rises, rose " +
                    std::to_string(highest - top));
            require(fastest_up < 40, std::string(powered ? "dying" : "late") + " body on a slope is never thrown up, at " +
                    std::to_string(fastest_up) + " units/s");
            if (powered) {
                require(at_end.z - surface(at_end.x) < 45, "the dying body lies on the slope when its clip ends, " +
                        std::to_string(at_end.z - surface(at_end.x)) + " above it");
                std::printf("slope death: pelvis %.1f above the slope at the clip end, fastest rise %.1f units/s\n",
                            at_end.z - surface(at_end.x), fastest_up);
            }
        }
    }
    // 10. A round that hits a dying body moves the part it hits most; 60 and 240 updates per second match.
    {
        const auto dying_run = [&](bool shoot, unsigned frame_ms) {
            Run run(flat);
            run.world->advance(run.tick); // The same step clock for every rate.
            ToppleClip clip(standing, identity_matrix(), run.tick);
            run.driver = &clip;
            RagdollSpawn dying = request(22, mesh, standing, identity_matrix());
            dying.standing = Vec3{0, 0, -5};
            dying.hull = {{-16, -16, -50}, {16, 16, 50}};
            dying.powered = true;
            require(run.world->spawn(dying), "dying spawn");
            run.simulate(400, frame_ms);
            if (shoot) {
                const Vec3 head = origin(run.drawn(22, identity_matrix(), bones)[bone(mesh, "Bip01 Head")]);
                require(run.world->shot({head.x, head.y - 300, head.z + 3}, {0, 1, 0}, 600, 57), "round hits the dying head");
            }
            run.simulate(96, frame_ms);
            return run.drawn(22, identity_matrix(), bones);
        };
        const auto calm = dying_run(false, 16), hit = dying_run(true, 16);
        std::vector<float> moved(bones);
        for (std::size_t j = 0; j != bones; ++j) moved[j] = length(origin(hit[j]) - origin(calm[j]));
        const float head = moved[bone(mesh, "Bip01 Head")];
        for (const char* other : {"Bip01 Pelvis", "Bip01 L Foot", "Bip01 R Foot", "Bip01 L Hand", "Bip01 R Hand"})
            require(head > 1.4f * moved[bone(mesh, other)] + 1, std::string("the hit head moves more than ") + other + ": " +
                    std::to_string(head) + " against " + std::to_string(moved[bone(mesh, other)]));
        std::printf("dying hit: head %.1f, pelvis %.1f, feet %.1f units off the unhit body after 0.1 s\n", head,
                    moved[bone(mesh, "Bip01 Pelvis")], moved[bone(mesh, "Bip01 L Foot")]);
        const auto fast = dying_run(false, 4);
        require(std::memcmp(fast.data(), calm.data(), bones * sizeof(Matrix)) == 0, "a dying body is the same at 60 and 240 updates per second");
        // At most max_awake bodies are powered; the next one waits for its clip's end.
        Run crowd(flat);
        for (std::uint32_t i = 0; i != RagdollWorld::max_awake; ++i) {
            RagdollSpawn many = request(200 + i, mesh, standing, translation({-900.0f + 150 * i, 0, 0}));
            many.powered = true;
            require(crowd.world->spawn(many), "powered crowd");
        }
        RagdollSpawn ninth = request(300, mesh, standing, translation({600, 400, 0}));
        ninth.powered = true;
        require(!crowd.world->can_power() && !crowd.world->spawn(ninth), "at most max_awake bodies are powered");
        ninth.powered = false;
        require(crowd.world->spawn(ninth), "a late body starts unpowered");
        crowd.simulate(64);
        require(crowd.world->stats().powered == RagdollWorld::max_awake && crowd.world->stats().awake <= RagdollWorld::max_awake + 1,
                "powered bodies stay awake");
    }
    std::puts("ragdoll check passed");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
