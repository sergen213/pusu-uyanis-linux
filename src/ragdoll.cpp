#include "ragdoll.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLockInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Collision/SimShapeFilter.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pusu {
namespace {
using namespace JPH;
using V3 = JPH::Vec3; // pusu::Vec3 is the plain game vector.

// The character hull is 98.168 game units tall; treat that as a 1.75 m person so
// the solver's tolerances (given in metres) fit the bodies.
constexpr float unit = 1.75f / 98.168f;
// The reverse-engineered character mover falls at 800 units/s^2; corpses match it.
constexpr float gravity = 800.0f * unit;
constexpr float step_seconds = 1.0f / RagdollWorld::steps_per_second;
constexpr unsigned settle_steps = 3 * RagdollWorld::steps_per_second;
constexpr unsigned ease_steps = 12, max_ease_steps = 24; // A deep lift rises at about 120 units per second.
constexpr float max_lift = 48; // Game units: a little under half a body height.
// A clip that ends across a mound or up a flight of steps can bury the body
// deeper; it may be lifted further while its pelvis stays below this height
// over the centre of the standing hull, so a body is never put on top of a wall.
constexpr float max_buried_lift = 96, lift_over_standing = 24;
// An actor standing on a brush it ignores (a wall top) can have its feet this deep in it.
constexpr float max_feet_sink = 36;
constexpr float degrees = JPH_PI / 180.0f;

// Powered dying bodies. The joint motors follow the clip at full strength for
// the first `fade_begin` of it and let go smoothly until `fade_end`, so the body
// gives way while it falls and is limp well before the clip ends.
constexpr float fade_begin = .1f, fade_end = .7f;
// A motor is a spring of stiffness `motor_stiffness` times its torque per radian,
// capped at that torque. Its own frequency would only see the two parts it
// joins, far too soft to carry the body above a knee or a hip.
constexpr float motor_stiffness = 6, motor_damping = .04f;
// The pelvis follows the clip sideways and in its turn with a soft, capped
// push; it is never held up, so a body over a drop or a slope falls onto it.
constexpr float root_frequency = 1.5f;    // Hz.
constexpr float root_force = .5f;         // Of the body's weight, at full strength.
constexpr float root_torque = 1.0f;       // Body weight times one metre, at full strength.
constexpr unsigned hit_steps = 30;        // A hit part goes weak for 0.5 s.
// A dying body is still braced by its muscles; the round is given more push so
// that the part visibly gives way against them.
constexpr float dying_hit = 1.5f;
constexpr unsigned stagger_steps = 36;    // A blast weakens the whole body for 0.6 s.
// Friction of a body on the ground or a prop: clothes on concrete, stone and wood. A body
// lying on a slope up to about 33 degrees stays where it fell; steeper ground lets it slide.
constexpr float ground_friction = .65f;
// A shoe on stone; a planted foot slips a little sooner, so a round in a leg still swings it.
constexpr float foot_friction = .5f;
// Parts never move faster than a fall from the deepest drop around the body (plus a metre),
// and never slower than this (m/s): a round jerks a head or a hand to up to about 17 m/s.
constexpr float min_speed_limit = 20, max_speed_limit = 25;
// Where the ground is looked for around a starting body (game units), and how far down.
constexpr float drop_reach = 150, floor_search = 3000;
// The level's invisible helper brushes (clip, shd_invisible_*: no solid contents bit) that
// lie at most this far (game units) over real solid geometry are left out of the ragdolls'
// collision. They smooth stairs and rough ground into ramps for the player; a body falls
// onto the real steps under them. Helper brushes with nothing solid close under them
// (invisible walls, floors over gaps) stay.
constexpr float cover_depth = 40;
// A round turns and jerks the part it hits at full strength; it moves the body as a whole
// (its centre of mass) by at most this much (kg m/s, for a 75 kg body), never upwards.
// Rounds that follow quickly share the allowance, which comes back at `carry_rate` per second.
constexpr float shot_carry = 60, carry_rate = 45;
// All rounds that reach one body within a moment (a shotgun's pellets, a burst) share
// `shot_jolt` kg m/s for the part they hit, coming back at `jolt_rate` per second.
constexpr float shot_jolt = 150, jolt_rate = 600;

constexpr ObjectLayer layer_level = 0, layer_prop = 1, layer_corpse = 2;
constexpr BroadPhaseLayer broad_static(0), broad_moving(1);

void trace(const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    std::vfprintf(stderr, format, arguments);
    va_end(arguments);
    std::fputc('\n', stderr);
}

// Process-wide library registration, shared by every world.
struct Runtime {
    Runtime() {
        RegisterDefaultAllocator();
        Trace = trace;
        Factory::sInstance = new Factory;
        RegisterTypes();
    }
    ~Runtime() {
        UnregisterTypes();
        delete Factory::sInstance;
        Factory::sInstance = nullptr;
    }
};
void runtime() { static Runtime instance; }

struct Layers {
    BroadPhaseLayerInterfaceTable broad{3, 2};
    ObjectLayerPairFilterTable pairs{3};
    Layers() {
        broad.MapObjectToBroadPhaseLayer(layer_level, broad_static);
        broad.MapObjectToBroadPhaseLayer(layer_prop, broad_moving);
        broad.MapObjectToBroadPhaseLayer(layer_corpse, broad_moving);
        pairs.EnableCollision(layer_corpse, layer_level);
        pairs.EnableCollision(layer_corpse, layer_prop);
        pairs.EnableCollision(layer_corpse, layer_corpse);
    }
};

Mat44 matrix(const Matrix& m) {
    return Mat44(Vec4(m[0], m[1], m[2], m[3]), Vec4(m[4], m[5], m[6], m[7]),
                 Vec4(m[8], m[9], m[10], m[11]), Vec4(m[12], m[13], m[14], m[15]));
}
Matrix matrix(Mat44Arg m) {
    Matrix out;
    for (unsigned column = 0; column != 4; ++column) {
        const Vec4 value = m.GetColumn4(column);
        out[column * 4] = value.GetX(); out[column * 4 + 1] = value.GetY();
        out[column * 4 + 2] = value.GetZ(); out[column * 4 + 3] = value.GetW();
    }
    return out;
}
bool finite(Mat44Arg m) {
    for (unsigned column = 0; column != 4; ++column)
        if (m.GetColumn4(column).IsNaN()) return false;
    const V3 t = m.GetTranslation();
    return std::abs(t.GetX()) < 1e7f && std::abs(t.GetY()) < 1e7f && std::abs(t.GetZ()) < 1e7f;
}
// Nearest rotation plus translation of an animated bone matrix. Blended or
// unnormalised animation keys can leave a little scale and skew in it.
bool rigid(Mat44Arg m, Mat44& out) {
    if (!finite(m)) return false;
    V3 x = m.GetAxisX(), y = m.GetAxisY();
    if (x.LengthSq() < 1e-8f || y.LengthSq() < 1e-8f) return false;
    x = x.Normalized();
    y = y - x * x.Dot(y);
    if (y.LengthSq() < 1e-8f) return false;
    y = y.Normalized();
    const V3 z = x.Cross(y);
    if (z.Dot(m.GetAxisZ()) <= 0) return false; // Mirrored bones cannot be rigid bodies.
    out = Mat44(Vec4(x, 0), Vec4(y, 0), Vec4(z, 0), Vec4(m.GetTranslation(), 1));
    return true;
}
V3 perpendicular(Vec3Arg value, Vec3Arg axis, Vec3Arg fallback) {
    V3 result = value - axis * axis.Dot(value);
    if (result.LengthSq() < 1e-6f) result = fallback - axis * axis.Dot(fallback);
    if (result.LengthSq() < 1e-6f) result = axis.GetNormalizedPerpendicular();
    return result.Normalized();
}

enum class Role { pelvis, spine, chest, head, upper_arm, forearm, hand, thigh, calf, foot };
struct Slot {
    std::string_view bone;
    Role role;
    int parent;             // Index into `slots`.
    std::string_view tip;   // Bone whose origin ends this part.
    bool required;
    float share;            // Fraction of the body mass.
};
// 3ds Max Biped names shared by every character model of the game.
constexpr std::array<Slot, 16> slots{{
    {"Bip01 Pelvis", Role::pelvis, -1, "Bip01 Spine", true, .14f},
    {"Bip01 Spine", Role::spine, 0, "Bip01 Spine1", true, .14f},
    {"Bip01 Spine1", Role::chest, 1, "Bip01 Head", true, .20f},
    {"Bip01 Head", Role::head, 2, "", true, .07f},
    {"Bip01 L UpperArm", Role::upper_arm, 2, "Bip01 L Forearm", true, .03f},
    {"Bip01 L Forearm", Role::forearm, 4, "Bip01 L Hand", true, .02f},
    {"Bip01 L Hand", Role::hand, 5, "Bip01 L Finger0", false, .01f},
    {"Bip01 R UpperArm", Role::upper_arm, 2, "Bip01 R Forearm", true, .03f},
    {"Bip01 R Forearm", Role::forearm, 7, "Bip01 R Hand", true, .02f},
    {"Bip01 R Hand", Role::hand, 8, "Bip01 R Finger0", false, .01f},
    {"Bip01 L Thigh", Role::thigh, 0, "Bip01 L Calf", true, .10f},
    {"Bip01 L Calf", Role::calf, 10, "Bip01 L Foot", true, .05f},
    {"Bip01 L Foot", Role::foot, 11, "Bip01 L Toe0", false, .02f},
    {"Bip01 R Thigh", Role::thigh, 0, "Bip01 R Calf", true, .10f},
    {"Bip01 R Calf", Role::calf, 13, "Bip01 R Foot", true, .05f},
    {"Bip01 R Foot", Role::foot, 14, "Bip01 R Toe0", false, .02f},
}};

struct Joint {
    bool hinge{};
    // Hinge: axis and normal. Swing-twist: twist and plane axis. In bone space.
    V3 axis_parent, side_parent, axis_child, side_child;
    float minimum{}, maximum{};           // Hinge angle or twist, radians.
    float normal_cone{}, plane_cone{};    // Swing half angles, radians.
    float friction{};                     // N m.
};
struct Part {
    int bone{}, parent{-1};
    Role role{};
    RefConst<Shape> shape;
    float mass{};
    Joint joint;
};
struct Template {
    const Mesh* mesh{};
    std::vector<Part> parts;
    std::vector<int> bone_part;     // Mesh bone -> part that carries it.
    std::vector<std::uint8_t> apart; // [a * parts + b], a < b: the two parts may collide with each other.
    bool valid{};
};

// True when the shapes of two parts overlap with their bones at the given frames (game units).
bool touching(const Part& a, Mat44Arg frame_a, const Part& b, Mat44Arg frame_b) {
    const auto centre = [](const Part& part, Mat44Arg frame) {
        return Mat44::sRotationTranslation(frame.GetQuaternion().Normalized(), frame.GetTranslation() * unit) *
               Mat44::sTranslation(part.shape->GetCenterOfMass());
    };
    const CollideShapeSettings settings;
    AnyHitCollisionCollector<CollideShapeCollector> collector;
    CollisionDispatch::sCollideShapeVsShape(a.shape, b.shape, V3::sReplicate(1), V3::sReplicate(1), centre(a, frame_a),
                                            centre(b, frame_b), SubShapeIDCreator(), SubShapeIDCreator(), settings, collector);
    return collector.HadHit();
}

int bone_index(const Mesh& mesh, std::string_view name) {
    for (std::size_t i = 0; i != mesh.bones.size(); ++i)
        if (mesh.bones[i].name == name) return static_cast<int>(i);
    return -1;
}

// Motor torque at full strength for a 75 kg body, N m.
float motor_torque(Role role) {
    switch (role) {
    case Role::spine: return 260;
    case Role::chest: return 220;
    case Role::head: return 45;
    case Role::upper_arm: return 70;
    case Role::forearm: return 40;
    case Role::hand: return 10;
    case Role::thigh: return 320;
    case Role::calf: return 280;
    case Role::foot: return 50;
    default: return 0;
    }
}

struct Limits { float normal, plane, twist, friction; };
Limits limits(Role role) {
    switch (role) {
    case Role::spine: return {22, 18, 12, 8};
    case Role::chest: return {22, 18, 15, 8};
    case Role::head: return {35, 30, 50, 2};
    case Role::upper_arm: return {85, 85, 75, 3};
    case Role::thigh: return {62, 32, 25, 6};
    case Role::hand: return {50, 25, 15, .3f};
    case Role::foot: return {35, 15, 15, .8f};
    default: return {30, 30, 20, 2};
    }
}

// Builds the bodies, shapes and joints of one character model from its own
// skeleton and skinned vertices in the standing reference pose.
Template build_template(const Mesh& mesh, std::span<const Matrix> reference) {
    Template result;
    result.mesh = &mesh;
    const std::size_t bones = mesh.bones.size();
    if (bones == 0 || (!reference.empty() && reference.size() != bones)) return result;
    std::vector<Mat44> pose(bones), frame(bones);
    for (std::size_t i = 0; i != bones; ++i) {
        pose[i] = matrix(reference.empty() ? mesh.bones[i].global_bind : reference[i]);
        if (!rigid(pose[i], frame[i])) return result;
    }
    std::array<int, slots.size()> slot_part;
    slot_part.fill(-1);
    for (std::size_t s = 0; s != slots.size(); ++s) {
        const int bone = bone_index(mesh, slots[s].bone);
        if (bone < 0) {
            if (slots[s].required) return result;
            continue;
        }
        Part part;
        part.bone = bone;
        part.role = slots[s].role;
        int parent = slots[s].parent;
        while (parent >= 0 && slot_part[static_cast<std::size_t>(parent)] < 0)
            parent = slots[static_cast<std::size_t>(parent)].parent;
        part.parent = parent < 0 ? -1 : slot_part[static_cast<std::size_t>(parent)];
        slot_part[s] = static_cast<int>(result.parts.size());
        result.parts.push_back(std::move(part));
    }
    auto& parts = result.parts;
    // Every other bone rides on the nearest part above it, or on the pelvis.
    result.bone_part.assign(bones, 0);
    std::vector<int> part_of_bone(bones, -1);
    for (std::size_t p = 0; p != parts.size(); ++p) part_of_bone[static_cast<std::size_t>(parts[p].bone)] = static_cast<int>(p);
    for (std::size_t j = 0; j != bones; ++j) {
        int current = static_cast<int>(j), guard = static_cast<int>(bones) + 1;
        while (current >= 0 && part_of_bone[static_cast<std::size_t>(current)] < 0 && guard--)
            current = mesh.bones[static_cast<std::size_t>(current)].parent;
        result.bone_part[j] = current >= 0 && guard > 0 ? part_of_bone[static_cast<std::size_t>(current)] : 0;
    }

    // Body axes of the standing figure: up, the way the toes point, and its left.
    const V3 up = V3::sAxisZ();
    V3 forward = V3::sZero();
    for (const char* side : {"L", "R"}) {
        const int foot = bone_index(mesh, std::string("Bip01 ") + side + " Foot");
        const int toe = bone_index(mesh, std::string("Bip01 ") + side + " Toe0");
        if (foot >= 0 && toe >= 0)
            forward += pose[static_cast<std::size_t>(toe)].GetTranslation() - pose[static_cast<std::size_t>(foot)].GetTranslation();
    }
    forward -= up * up.Dot(forward);
    forward = forward.LengthSq() > 1e-4f ? forward.Normalized() : V3(0, -1, 0);
    const V3 left = up.Cross(forward).Normalized();

    // Fit one shape per part around the vertices it carries.
    float volume = 0;
    std::vector<float> volumes(parts.size());
    for (std::size_t p = 0; p != parts.size(); ++p) {
        const Mat44 to_part = frame[static_cast<std::size_t>(parts[p].bone)].InversedRotationTranslation();
        V3 low = V3::sReplicate(FLT_MAX), high = V3::sReplicate(-FLT_MAX);
        bool any = false;
        for (std::size_t j = 0; j != bones; ++j) {
            if (result.bone_part[j] != static_cast<int>(p)) continue;
            const Mat44 skin = to_part * pose[j] * matrix(mesh.bones[j].inverse_bind);
            for (const auto vertex : mesh.bones[j].vertices) {
                if (vertex >= mesh.positions.size()) continue;
                const auto& source = mesh.positions[vertex];
                if (!std::isfinite(source.x) || !std::isfinite(source.y) || !std::isfinite(source.z)) continue;
                const V3 point = skin * V3(source.x, source.y, source.z);
                low = V3::sMin(low, point); high = V3::sMax(high, point);
                any = true;
            }
        }
        const auto slot = static_cast<std::size_t>(std::find(slot_part.begin(), slot_part.end(), static_cast<int>(p)) - slot_part.begin());
        if (!any) {
            // A part without skin: a thin capsule along the bone to its tip.
            const int tip = bone_index(mesh, slots[slot].tip);
            float length = 6;
            if (tip >= 0) length = std::max(2.0f, (pose[static_cast<std::size_t>(tip)].GetTranslation() -
                pose[static_cast<std::size_t>(parts[p].bone)].GetTranslation()).Length());
            low = V3(0, -length * .15f, -length * .15f);
            high = V3(length, length * .15f, length * .15f);
        }
        const V3 center = (low + high) * .5f * unit;
        V3 half = (high - low) * .5f * unit;
        const Role role = parts[p].role;
        const bool limb = role == Role::upper_arm || role == Role::forearm || role == Role::thigh || role == Role::calf;
        RefConst<Shape> inner;
        Quat rotation = Quat::sIdentity();
        if (limb) {
            const int axis = half.GetHighestComponentIndex();
            const float other = (half.GetX() + half.GetY() + half.GetZ() - half[static_cast<uint>(axis)]) * .5f;
            const float radius = std::max(.012f, other * .8f);
            const float half_height = std::max(.005f, half[static_cast<uint>(axis)] - radius);
            inner = new CapsuleShape(half_height, radius);
            if (axis == 0) rotation = Quat::sRotation(V3::sAxisZ(), -.5f * JPH_PI);
            else if (axis == 2) rotation = Quat::sRotation(V3::sAxisX(), .5f * JPH_PI);
            volumes[p] = JPH_PI * radius * radius * (2 * half_height + 4.0f / 3.0f * radius);
        } else {
            // Slightly inside the skin, so the visible body lies on the ground.
            half = V3::sMax(half * .88f, V3::sReplicate(.012f));
            const float edge = std::min(.03f, half.ReduceMin() * .3f);
            inner = new BoxShape(half, edge);
            volumes[p] = 8 * half.GetX() * half.GetY() * half.GetZ();
        }
        volume += volumes[p];
        parts[p].shape = new RotatedTranslatedShape(center, rotation, inner);
    }
    // About the density of a person, with the game's usual build as a floor and a ceiling.
    const float mass = std::clamp(volume * 800.0f, 55.0f, 115.0f);
    float shares = 0;
    for (std::size_t s = 0; s != slots.size(); ++s) if (slot_part[s] >= 0) shares += slots[s].share;
    for (std::size_t s = 0; s != slots.size(); ++s)
        if (slot_part[s] >= 0) parts[static_cast<std::size_t>(slot_part[s])].mass = mass * slots[s].share / shares;

    // Joints, described in the standing pose and stored in each bone's own space.
    for (std::size_t s = 0; s != slots.size(); ++s) {
        if (slot_part[s] < 0) continue;
        auto& part = parts[static_cast<std::size_t>(slot_part[s])];
        if (part.parent < 0) continue;
        const auto& parent = parts[static_cast<std::size_t>(part.parent)];
        const Mat44& child_frame = frame[static_cast<std::size_t>(part.bone)];
        const Mat44& parent_frame = frame[static_cast<std::size_t>(parent.bone)];
        const V3 origin = child_frame.GetTranslation();
        const V3 parent_origin = parent_frame.GetTranslation();
        const int tip = bone_index(mesh, slots[s].tip);
        // Direction of this part, and of the part it hangs from.
        V3 along = tip >= 0 ? pose[static_cast<std::size_t>(tip)].GetTranslation() - origin : origin - parent_origin;
        along = along.LengthSq() > 1e-4f ? along.Normalized() : child_frame.GetAxisX();
        V3 above = origin - parent_origin;
        above = above.LengthSq() > 1e-4f ? above.Normalized() : along;
        const auto to_parent = [&](Vec3Arg v) { return parent_frame.Multiply3x3Transposed(v); };
        const auto to_child = [&](Vec3Arg v) { return child_frame.Multiply3x3Transposed(v); };
        Joint joint;
        if (part.role == Role::calf || part.role == Role::forearm) {
            // One-way hinge. A knee folds the shin backwards, an elbow lifts the forearm forwards.
            const V3 toward = part.role == Role::calf ? -forward : forward;
            V3 hinge = above.Cross(toward);
            if (hinge.LengthSq() < 1e-4f) hinge = part.role == Role::calf ? left : -left;
            hinge = hinge.Normalized();
            joint.hinge = true;
            joint.axis_parent = to_parent(hinge);
            joint.side_parent = to_parent(perpendicular(above, hinge, toward));
            joint.axis_child = to_child(hinge);
            joint.side_child = to_child(perpendicular(along, hinge, toward));
            joint.minimum = -3 * degrees;
            joint.maximum = (part.role == Role::calf ? 140 : 140) * degrees;
            joint.friction = part.role == Role::calf ? 3.0f : 1.5f;
        } else {
            const Limits limit = limits(part.role);
            // Wrists and ankles twist about the limb they end, not about the hand or foot.
            const V3 twist = part.role == Role::hand || part.role == Role::foot ? above : along;
            const V3 plane = perpendicular(left, twist, forward);
            V3 centre = twist;
            if (part.role == Role::thigh) {
                // A hip swings far forwards and little backwards.
                centre = (twist * std::cos(28 * degrees) + perpendicular(forward, twist, up) * std::sin(28 * degrees)).Normalized();
            } else if (part.role == Role::upper_arm) {
                // A shoulder reaches out and forwards more than across the chest or behind the back.
                const float outward = left.Dot(origin - parent_origin) >= 0 ? 1.0f : -1.0f;
                centre = (twist + left * (.6f * outward) + forward * .45f).Normalized();
            }
            const Quat offset = Quat::sFromTo(twist, centre);
            joint.axis_parent = to_parent(centre);
            joint.side_parent = to_parent(offset * plane);
            joint.axis_child = to_child(twist);
            joint.side_child = to_child(plane);
            joint.normal_cone = limit.normal * degrees;
            joint.plane_cone = limit.plane * degrees;
            joint.minimum = -limit.twist * degrees;
            joint.maximum = limit.twist * degrees;
            joint.friction = limit.friction;
        }
        part.joint = joint;
    }

    // Jointed parts never collide with each other. Neither do parts that already
    // touch in the standing pose, such as the two thighs or a hand beside a hip.
    result.apart.assign(parts.size() * parts.size(), 0);
    for (std::size_t a = 0; a != parts.size(); ++a)
        for (std::size_t b = a + 1; b != parts.size(); ++b)
            result.apart[a * parts.size() + b] =
                parts[a].parent != static_cast<int>(b) && parts[b].parent != static_cast<int>(a) &&
                !touching(parts[a], frame[static_cast<std::size_t>(parts[a].bone)], parts[b], frame[static_cast<std::size_t>(parts[b].bone)]);
    result.valid = true;
    return result;
}

struct Corpse {
    std::uint32_t owner{};
    const Template* model{};
    std::vector<BodyID> bodies;
    std::vector<Ref<Constraint>> joints;
    // Body transforms at the last two steps, in game units, for drawing between steps.
    std::vector<V3> previous_position, position;
    std::vector<Quat> previous_rotation, rotation;
    std::vector<Mat44> attached;   // Per mesh bone, relative to its part.
    V3 start{};                  // Pelvis position at the hand-off.
    std::uint64_t serial{};
    unsigned awake_steps{};
    std::vector<BodyID> passable;  // Props the body started inside; they never push it.
    float raised{};                // Height added at the hand-off to clear the ground.
    unsigned ease_steps{};         // Steps left until the drawn body has caught up with it.
    unsigned ease_total{};         // Length of that ease.
    bool simulated{}, awake{};
    // Powered while the dying clip plays (see RagdollWorld::State::drive).
    bool powered{}, has_target{};
    float mass{}, progress{};
    float carry{shot_carry};        // Push rounds may still give the whole body (kg m/s, 75 kg body).
    float jolt{shot_jolt};          // Impulse rounds may still give the parts they hit (kg m/s, 75 kg body).
    std::vector<int> joint;         // Per part: index into `joints`, -1 for the pelvis.
    std::vector<Mat44> target;      // Per part: the clip's bone frame in game units.
    V3 previous_target{};           // The clip's pelvis one step earlier.
    bool lost{};                    // Fell below the level: frozen there, never woken.
    std::vector<unsigned> weak;     // Per part: steps of a hit still weakening its joint.
    unsigned hit{}, stagger{};      // Steps of a hit anywhere, and of a blast.
    bool trunk{};                   // The last hit was in the pelvis, spine or chest: the whole body gives way.
    // PUSU_RAGDOLL_LOG=3 only: what happened to the body in the last step.
    std::uint32_t touching{};       // Parts in contact with the level or a prop (bit per part).
    float penetration{};            // Deepest contact, metres.
    float root_push{}, root_twist{}; // Pelvis drive force (N) and torque (N m).
    unsigned logged{};              // Steps written to the log.
};

struct Prop {
    BodyID body;
    Matrix world{};
    Bounds bounds{};
    V3 half{};
    std::uint64_t stamp{};
    bool moving{};
};

struct LevelJob {
    std::thread thread;
    std::atomic<bool> cancel{false};
    Ref<Shape> shape;
    unsigned hulls{}, covers{}, skipped_sides{}, skipped_points{}, skipped_hull{};
    double milliseconds{};
};

// Corner points of one convex brush, from the intersections of its planes.
void brush_points(std::span<const std::array<double, 4>> planes, Array<V3>& points) {
    points.clear();
    const auto cross = [](const double* a, const double* b, double* out) {
        out[0] = a[1] * b[2] - a[2] * b[1]; out[1] = a[2] * b[0] - a[0] * b[2]; out[2] = a[0] * b[1] - a[1] * b[0];
    };
    for (std::size_t i = 0; i < planes.size(); ++i) {
        for (std::size_t j = i + 1; j < planes.size(); ++j) {
            double ij[3];
            cross(planes[i].data(), planes[j].data(), ij);
            if (ij[0] * ij[0] + ij[1] * ij[1] + ij[2] * ij[2] < 1e-10) continue;
            for (std::size_t k = j + 1; k < planes.size(); ++k) {
                const double determinant = ij[0] * planes[k][0] + ij[1] * planes[k][1] + ij[2] * planes[k][2];
                if (std::abs(determinant) < 1e-7) continue;
                double jk[3], ki[3];
                cross(planes[j].data(), planes[k].data(), jk);
                cross(planes[k].data(), planes[i].data(), ki);
                double point[3];
                for (int c = 0; c != 3; ++c)
                    point[c] = (planes[i][3] * jk[c] + planes[j][3] * ki[c] + planes[k][3] * ij[c]) / determinant;
                bool inside = true;
                for (const auto& plane : planes)
                    if (plane[0] * point[0] + plane[1] * point[1] + plane[2] * point[2] - plane[3] > .05) { inside = false; break; }
                if (!inside) continue;
                const V3 corner(static_cast<float>(point[0] * unit), static_cast<float>(point[1] * unit), static_cast<float>(point[2] * unit));
                bool known = false;
                for (const V3& existing : points)
                    if ((existing - corner).LengthSq() < 1e-8f) { known = true; break; }
                if (!known) points.push_back(corner);
            }
        }
    }
}
} // namespace

struct RagdollWorld::State {
    Layers layers;
    ObjectVsBroadPhaseLayerFilterTable broad_filter{layers.broad, 2, layers.pairs, 3};
    TempAllocatorImplWithMallocFallback temporary{8 * 1024 * 1024};
    JobSystemSingleThreaded jobs{cMaxPhysicsJobs};
    PhysicsSystem physics;
    LevelJob level;
    BodyID level_body;
    RefConst<Shape> level_shape;
    // The game's sweeps are only stopped on the way into a brush. Some maps wrap
    // whole rooms in a brush whose shader counts as solid; everything in the room
    // is inside it and moves freely. A hull that holds a standing actor is such a
    // volume: it is open space, never an obstacle.
    std::vector<const Shape*> open;
    bool is_open(const Shape* shape) const { return std::find(open.begin(), open.end(), shape) != open.end(); }
    struct OpenInSimulation final : SimShapeFilter {
        const State* state{};
        bool ShouldCollide(const Body& first, const Shape* first_shape, const SubShapeID&,
                           const Body& second, const Shape* second_shape, const SubShapeID&) const override {
            if (state->open.empty()) return true;
            if (first.GetID() == state->level_body) return !state->is_open(first_shape);
            if (second.GetID() == state->level_body) return !state->is_open(second_shape);
            return true;
        }
    } open_simulation;
    struct OpenInQueries final : ShapeFilter {
        const State* state{};
        bool ShouldCollide(const Shape* shape, const SubShapeID&) const override { return !state->is_open(shape); }
        bool ShouldCollide(const Shape*, const SubShapeID&, const Shape* shape, const SubShapeID&) const override {
            return !state->is_open(shape);
        }
    } open_queries;
    std::vector<std::unique_ptr<Template>> templates;
    std::vector<Corpse> corpses;
    std::unordered_map<std::uint64_t, Prop> props;
    std::uint64_t prop_stamp{}, serial{};
    std::uint32_t origin_tick{}, last_tick{};
    std::uint64_t steps_done{};
    bool clock_started{};
    float alpha{1};
    unsigned pending_prop_steps{1};
    // Runs inside physics.Update on this thread (the job system is single-threaded).
    struct Contacts final : ContactListener {
        State* state{};
        ValidateResult OnContactValidate(const Body& first, const Body& second, RVec3Arg, const CollideShapeResult&) override {
            const Body* corpse = first.GetObjectLayer() == layer_corpse ? &first : &second;
            const Body* prop = first.GetObjectLayer() == layer_prop ? &first : &second;
            if (corpse != prop && corpse->GetObjectLayer() == layer_corpse && prop->GetObjectLayer() == layer_prop)
                if (const Corpse* owner = state->find(static_cast<std::uint32_t>(corpse->GetUserData())))
                    if (std::find(owner->passable.begin(), owner->passable.end(), prop->GetID()) != owner->passable.end())
                        return ValidateResult::RejectAllContactsForThisBodyPair;
            return ValidateResult::AcceptAllContactsForThisBodyPair;
        }
        void OnContactAdded(const Body& first, const Body& second, const ContactManifold& manifold, ContactSettings& settings) override {
            if (state->log > 1) state->deepest_contact = std::max(state->deepest_contact, manifold.mPenetrationDepth);
            touch(first, second, manifold, settings);
        }
        void OnContactPersisted(const Body& first, const Body& second, const ContactManifold& manifold, ContactSettings& settings) override {
            touch(first, second, manifold, settings);
        }
        // A dying body that rests on the level or a prop somewhere can push itself.
        void touch(const Body& first, const Body& second, const ContactManifold& manifold, ContactSettings& settings) {
            const bool a = first.GetObjectLayer() == layer_corpse, b = second.GetObjectLayer() == layer_corpse;
            if (a == b) return;
            settings.mCombinedFriction = (a ? first : second).GetFriction();
            const Body& body = a ? first : second;
            const auto owner = static_cast<std::uint32_t>(body.GetUserData());
            auto& list = state->supported;
            if (std::find(list.begin(), list.end(), owner) == list.end()) list.push_back(owner);
            if (state->log > 2)
                if (Corpse* corpse = state->find(owner)) {
                    const auto part = std::find(corpse->bodies.begin(), corpse->bodies.end(), body.GetID()) - corpse->bodies.begin();
                    if (part < 32) corpse->touching |= 1u << part;
                    corpse->penetration = std::max(corpse->penetration, manifold.mPenetrationDepth);
                }
        }
    } contacts;
    RagdollStats stats;
    std::vector<Matrix> drive_pose; // Scratch for RagdollDriver::target.
    std::vector<std::uint32_t> supported, was_supported; // Corpses touching the level or a prop in this / the last step.
    int log{};
    float deepest_contact{}; // PUSU_RAGDOLL_LOG=2: deepest new contact in the last step, metres.
    float bottom{-1e9f};     // Game units: a pelvis below this has fallen out of the level.

    State() {
        physics.Init(16384, 0, 16384, 8192, layers.broad, broad_filter, layers.pairs);
        physics.SetGravity(V3(0, 0, -gravity));
        PhysicsSettings settings = physics.GetPhysicsSettings();
        // A bounded solver that settles: no resting bounce, gentle push-out of
        // limbs that start inside a wall or stair, and an earlier sleep.
        settings.mNumVelocitySteps = 12;
        settings.mNumPositionSteps = 3;
        settings.mBaumgarte = .15f;
        settings.mPenetrationSlop = .01f;
        settings.mMaxPenetrationDistance = .12f;
        settings.mPointVelocitySleepThreshold = .07f;
        settings.mTimeBeforeSleep = .4f;
        settings.mMinVelocityForRestitution = 100;
        settings.mDeterministicSimulation = true;
        physics.SetPhysicsSettings(settings);
        contacts.state = this;
        physics.SetContactListener(&contacts);
        open_simulation.state = open_queries.state = this;
        physics.SetSimShapeFilter(&open_simulation);
        const char* value = std::getenv("PUSU_RAGDOLL_LOG");
        log = value && *value ? std::atoi(value) : 0;
    }

    BodyInterface& bodies() { return physics.GetBodyInterfaceNoLock(); }

    void finish_level() {
        if (!level.thread.joinable()) return;
        level.thread.join();
        stats.level_hulls = level.hulls;
        stats.level_build_ms = level.milliseconds;
        if (!level.shape) return;
        BodyCreationSettings settings(level.shape, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, layer_level);
        // A body touching the level or a prop uses its own part's friction (Contacts::touch,
        // ground_friction and foot_friction). The old .3 here (.39 with a body part) let a body
        // lying on the invisible 27 degree ramp over a flight of stairs slide its whole length.
        settings.mFriction = .3f;
        settings.mRestitution = 0;
        level_body = bodies().CreateAndAddBody(settings, EActivation::DontActivate);
        level_shape = level.shape;
        level.shape = nullptr;
        if (log) std::fprintf(stderr, "ragdoll: level collision %u hulls in %.1f ms (left out: %u invisible covers; skipped: %u sides, %u points, %u hull)\n", stats.level_hulls, stats.level_build_ms, level.covers, level.skipped_sides, level.skipped_points, level.skipped_hull);
    }

    Corpse* find(std::uint32_t owner) {
        for (auto& corpse : corpses) if (corpse.owner == owner) return &corpse;
        return nullptr;
    }
    const Template* model(const Mesh* mesh) const {
        for (const auto& known : templates) if (known->mesh == mesh) return known.get();
        return nullptr;
    }

    void read(Corpse& corpse) {
        auto& interface = bodies();
        for (std::size_t i = 0; i != corpse.bodies.size(); ++i) {
            RVec3 position; Quat rotation;
            interface.GetPositionAndRotation(corpse.bodies[i], position, rotation);
            corpse.position[i] = V3(position) / unit;
            corpse.rotation[i] = rotation;
        }
    }
    // Takes a corpse out of the simulation for good. It keeps its last pose.
    void retire(Corpse& corpse) {
        if (!corpse.simulated) return;
        auto& interface = bodies();
        for (auto& joint : corpse.joints) physics.RemoveConstraint(joint);
        corpse.joints.clear();
        for (const BodyID body : corpse.bodies) { interface.RemoveBody(body); interface.DestroyBody(body); }
        corpse.bodies.clear();
        corpse.previous_position = corpse.position;
        corpse.previous_rotation = corpse.rotation;
        corpse.simulated = corpse.awake = false;
    }
    void rest(Corpse& corpse) {
        auto& interface = bodies();
        for (const BodyID body : corpse.bodies) {
            interface.SetLinearAndAngularVelocity(body, V3::sZero(), V3::sZero());
            interface.DeactivateBody(body);
        }
        corpse.previous_position = corpse.position;
        corpse.previous_rotation = corpse.rotation;
        corpse.awake = false;
    }
    void wake(Corpse& corpse) {
        if (corpse.lost) return;
        auto& interface = bodies();
        for (const BodyID body : corpse.bodies) interface.ActivateBody(body);
        corpse.awake = true;
        if (!corpse.powered) corpse.awake_steps = 0;
        corpse.serial = ++serial;
    }
    unsigned powered_count() const {
        unsigned count = 0;
        for (const auto& corpse : corpses) count += corpse.simulated && corpse.powered;
        return count;
    }
    // The dying clip is over: motors off, joint friction back, the body may sleep.
    void release(Corpse& corpse) {
        if (!corpse.powered) return;
        corpse.powered = false;
        for (std::size_t p = 0; p != corpse.joint.size(); ++p) {
            if (corpse.joint[p] < 0) continue;
            Constraint* joint = corpse.joints[static_cast<std::size_t>(corpse.joint[p])].GetPtr();
            if (corpse.model->parts[p].joint.hinge) static_cast<HingeConstraint*>(joint)->SetMotorState(EMotorState::Off);
            else {
                auto* swing = static_cast<SwingTwistConstraint*>(joint);
                swing->SetSwingMotorState(EMotorState::Off);
                swing->SetTwistMotorState(EMotorState::Off);
            }
        }
        const auto& lock = physics.GetBodyLockInterfaceNoLock();
        for (const BodyID id : corpse.bodies)
            if (Body* body = lock.TryGetBody(id)) body->SetAllowSleeping(true);
        corpse.awake_steps = 0;
        corpse.serial = ++serial;
        if (log) std::fprintf(stderr, "ragdoll: %u released at clip progress %.2f\n", corpse.owner, corpse.progress);
    }
    // Strength of the motors over the dying clip: 1 at first, 0 from fade_end on.
    static float strength(float progress) {
        const float t = std::clamp((progress - fade_begin) / (fade_end - fade_begin), 0.0f, 1.0f);
        return 1 - t * t * (3 - 2 * t);
    }
    struct GroundLayers final : ObjectLayerFilter {
        bool ShouldCollide(ObjectLayer layer) const override { return layer == layer_level || layer == layer_prop; }
    };
    // Deepest drop to the ground (or a prop) under and around `at` within drop_reach, game
    // units; NAN when there is no floor straight under it within floor_search.
    float drop_around(Vec3Arg at) {
        const auto down = [&](Vec3Arg from) {
            ClosestHitCollisionCollector<CastRayCollector> hit;
            physics.GetNarrowPhaseQuery().CastRay(RRayCast(RVec3(from), V3(0, 0, -floor_search * unit)), RayCastSettings(), hit, {},
                                                  GroundLayers(), {}, open_queries);
            return hit.HadHit() ? hit.mHit.mFraction * floor_search : NAN;
        };
        const float under = down(at);
        if (std::isnan(under)) return NAN;
        float deepest = under;
        for (int k = 0; k != 8; ++k) {
            const float a = static_cast<float>(k) * JPH_PI / 4;
            const float d = down(at + V3(std::cos(a), std::sin(a), 0) * (drop_reach * unit));
            if (!std::isnan(d)) deepest = std::max(deepest, d);
        }
        return deepest;
    }
    // Before one step: points the joint motors of a powered corpse at the clip's
    // pose for the end of the step and pushes its pelvis after the clip's pelvis.
    void drive(Corpse& corpse, double time_ms, RagdollDriver* driver) {
        auto& interface = bodies();
        const auto& parts = corpse.model->parts;
        const std::size_t count = parts.size();
        if (driver) {
            drive_pose.resize(corpse.model->mesh->bones.size());
            Matrix world_matrix{};
            float progress = corpse.progress;
            Mat44 world;
            if (driver->target(corpse.owner, time_ms, drive_pose, world_matrix, progress) && rigid(matrix(world_matrix), world)) {
                std::array<Mat44, slots.size()> next;
                bool valid = true;
                for (std::size_t p = 0; p != count && valid; ++p)
                    valid = rigid(world * matrix(drive_pose[static_cast<std::size_t>(parts[p].bone)]), next[p]);
                if (valid) {
                    corpse.previous_target = corpse.has_target ? corpse.target[0].GetTranslation() : next[0].GetTranslation();
                    std::copy(next.begin(), next.begin() + static_cast<std::ptrdiff_t>(count), corpse.target.begin());
                    corpse.has_target = true;
                    corpse.progress = std::clamp(progress, corpse.progress, 1.0f);
                }
            }
        }
        for (const BodyID body : corpse.bodies) interface.ActivateBody(body);
        if (!corpse.has_target) return;
        float power = strength(corpse.progress);
        float root = power * power;
        if (corpse.stagger) { --corpse.stagger; power *= .2f; root = 0; }
        if (corpse.hit) {
            // A round in the trunk staggers the whole body; one in a limb only lets the body sway.
            const float back = 1 - static_cast<float>(corpse.hit) / hit_steps;
            if (corpse.trunk) { power *= .35f + .65f * back * back; root = 0; }
            else root *= .3f;
            --corpse.hit;
        }
        const float scale = corpse.mass / 75.0f;
        for (std::size_t p = 0; p != count; ++p) {
            if (corpse.joint[p] < 0) continue;
            const auto& part = parts[p];
            float own = power;
            if (corpse.weak[p]) {
                const float back = 1 - static_cast<float>(corpse.weak[p]) / hit_steps;
                own *= .1f + .9f * back * back;
                --corpse.weak[p];
            }
            Constraint* joint = corpse.joints[static_cast<std::size_t>(corpse.joint[p])].GetPtr();
            const float torque = motor_torque(part.role) * scale * own;
            const SpringSettings spring(ESpringMode::StiffnessAndDamping, torque * motor_stiffness, torque * motor_stiffness * motor_damping);
            const Mat44& parent = corpse.target[static_cast<std::size_t>(part.parent)];
            const Mat44& child = corpse.target[p];
            const EMotorState state = own > .02f ? EMotorState::Position : EMotorState::Off;
            if (part.joint.hinge) {
                auto* hinge = static_cast<HingeConstraint*>(joint);
                hinge->GetMotorSettings().mSpringSettings = spring;
                hinge->GetMotorSettings().SetTorqueLimit(torque);
                hinge->SetMotorState(state);
                const V3 axis = parent.Multiply3x3(part.joint.axis_parent), side1 = parent.Multiply3x3(part.joint.side_parent);
                const V3 side2 = child.Multiply3x3(part.joint.side_child);
                hinge->SetTargetAngle(std::atan2(side1.Cross(side2).Dot(axis), side1.Dot(side2)));
            } else {
                auto* swing = static_cast<SwingTwistConstraint*>(joint);
                swing->GetSwingMotorSettings().mSpringSettings = swing->GetTwistMotorSettings().mSpringSettings = spring;
                swing->GetSwingMotorSettings().SetTorqueLimit(torque);
                swing->GetTwistMotorSettings().SetTorqueLimit(torque);
                swing->SetSwingMotorState(state);
                swing->SetTwistMotorState(state);
                swing->SetTargetOrientationBS((parent.GetQuaternion().Conjugated() * child.GetQuaternion()).Normalized());
            }
        }
        // Without a foothold a body cannot steer itself: in the air it only falls.
        if (std::find(was_supported.begin(), was_supported.end(), corpse.owner) == was_supported.end()) return;
        if (root <= 0) return;
        // The pelvis: a capped horizontal spring after the clip's pelvis and a
        // capped turn towards its orientation. Nothing holds the body up.
        const BodyID pelvis = corpse.bodies[0];
        const float weight = corpse.mass * gravity;
        const float omega = 2 * JPH_PI * root_frequency;
        const V3 goal = corpse.target[0].GetTranslation() * unit;
        const V3 goal_speed = (corpse.target[0].GetTranslation() - corpse.previous_target) * (unit / step_seconds);
        V3 push = (goal - V3(interface.GetPosition(pelvis))) * (omega * omega) +
                  (goal_speed - interface.GetLinearVelocity(pelvis)) * (2 * omega);
        push = V3(push.GetX(), push.GetY(), 0) * corpse.mass;
        const float most = root_force * weight * root;
        if (push.Length() > most) push = push.Normalized() * most;
        interface.AddForce(pelvis, push);
        corpse.root_push = push.Length();
        Quat turn = corpse.target[0].GetQuaternion().Normalized() * interface.GetRotation(pelvis).Conjugated();
        if (turn.GetW() < 0) turn = -turn;
        V3 axis; float angle;
        turn.GetAxisAngle(axis, angle);
        // Stiffness of a body standing on its feet: weight times a metre per radian.
        V3 twist = axis * (angle * weight) - interface.GetAngularVelocity(pelvis) * (weight * .25f);
        const float limit = root_torque * weight * root;
        if (twist.Length() > limit) twist = twist.Normalized() * limit;
        if (!twist.IsNaN()) interface.AddTorque(pelvis, twist);
        corpse.root_twist = twist.Length();
    }
    // PUSU_RAGDOLL_LOG=3: one line per body and step, from its start until it sleeps
    // (at most 20 s): pelvis place and velocity, fastest part, parts in contact,
    // deepest contact, pelvis drive and the joint motors' total torque.
    void log_step(Corpse& corpse, double time_ms) {
        if (corpse.logged >= 20 * RagdollWorld::steps_per_second) return;
        ++corpse.logged;
        auto& interface = bodies();
        unsigned fastest_part = 0;
        float fastest = 0;
        for (std::size_t part = 0; part != corpse.bodies.size(); ++part) {
            const float speed = interface.GetLinearVelocity(corpse.bodies[part]).Length();
            if (speed > fastest) { fastest = speed; fastest_part = static_cast<unsigned>(part); }
        }
        float motor = 0;
        for (std::size_t p = 0; p != corpse.joint.size(); ++p) {
            if (corpse.joint[p] < 0) continue;
            const Constraint* joint = corpse.joints[static_cast<std::size_t>(corpse.joint[p])].GetPtr();
            if (corpse.model->parts[p].joint.hinge) motor += std::abs(static_cast<const HingeConstraint*>(joint)->GetTotalLambdaMotor());
            else {
                const auto* swing = static_cast<const SwingTwistConstraint*>(joint);
                motor += swing->GetTotalLambdaMotor().Length();
            }
        }
        const V3 at = V3(interface.GetPosition(corpse.bodies[0])) / unit;
        const V3 velocity = interface.GetLinearVelocity(corpse.bodies[0]) / unit;
        std::fprintf(stderr, "rdstep %u %u %.1f %d %.3f %.1f %.1f %.1f %.1f %.1f %.1f %u %.1f %x %.2f %.0f %.0f %.0f\n",
                     corpse.owner, corpse.logged, time_ms, corpse.powered ? 1 : 0, corpse.progress, at.GetX(), at.GetY(),
                     at.GetZ(), velocity.GetX(), velocity.GetY(), velocity.GetZ(), fastest_part, fastest / unit,
                     corpse.touching, corpse.penetration / unit, corpse.root_push, corpse.root_twist, motor / step_seconds);
    }

    void step(unsigned count, std::uint64_t first, RagdollDriver* driver) {
        const auto begin = std::chrono::steady_clock::now();
        for (unsigned index = 0; index != count; ++index) {
            const double time_ms = static_cast<double>(origin_tick) +
                static_cast<double>(first + index) * 1000.0 / RagdollWorld::steps_per_second;
            was_supported.swap(supported); // Contacts of the last step.
            supported.clear();
            if (log > 2)
                for (auto& corpse : corpses) { corpse.touching = 0; corpse.penetration = corpse.root_push = corpse.root_twist = 0; }
            for (auto& corpse : corpses)
                if (corpse.simulated && corpse.powered && !corpse.lost) drive(corpse, time_ms, driver);
            deepest_contact = 0;
            physics.Update(step_seconds, 1, &temporary, &jobs);
            ++stats.steps;
            auto& interface = bodies();
            unsigned awake = 0;
            for (auto& corpse : corpses) {
                if (!corpse.simulated) continue;
                bool active = false;
                for (const BodyID body : corpse.bodies) if (interface.IsActive(body)) { active = true; break; }
                if (!active) {
                    if (corpse.awake) {
                        read(corpse);
                        corpse.previous_position = corpse.position;
                        corpse.previous_rotation = corpse.rotation;
                        corpse.awake = false;
                        if (log) std::fprintf(stderr, "ragdoll: %u asleep after %u steps\n", corpse.owner, corpse.awake_steps);
                    }
                    continue;
                }
                corpse.previous_position = corpse.position;
                corpse.previous_rotation = corpse.rotation;
                read(corpse);
                if (corpse.position[0].GetZ() < bottom) {
                    // Through a gap in the level's collision: it stops there, out of sight.
                    for (const BodyID body : corpse.bodies) {
                        interface.SetLinearAndAngularVelocity(body, V3::sZero(), V3::sZero());
                        interface.DeactivateBody(body);
                    }
                    corpse.lost = true;
                    corpse.awake = false;
                    if (log) std::fprintf(stderr, "ragdoll: %u fell out of the level\n", corpse.owner);
                    continue;
                }
                corpse.awake = true;
                ++corpse.awake_steps;
                if (corpse.ease_steps) --corpse.ease_steps;
                if (log > 2) log_step(corpse, time_ms);
                corpse.carry = std::min(shot_carry, corpse.carry + carry_rate * step_seconds);
                corpse.jolt = std::min(shot_jolt, corpse.jolt + jolt_rate * step_seconds);
                if (log > 1 && corpse.awake_steps <= 60) {
                    unsigned fastest_part = 0;
                    float fastest = 0;
                    for (std::size_t part = 0; part != corpse.bodies.size(); ++part) {
                        const float speed = interface.GetLinearVelocity(corpse.bodies[part]).Length();
                        if (speed > fastest) { fastest = speed; fastest_part = static_cast<unsigned>(part); }
                    }
                    const V3 pelvis = interface.GetLinearVelocity(corpse.bodies[0]) / unit;
                    std::fprintf(stderr, "ragdoll: %u step %u pelvis velocity %.0f %.0f %.0f fastest part %u %.0f u/s deepest new contact %.1f\n",
                                 corpse.owner, corpse.awake_steps, pelvis.GetX(), pelvis.GetY(), pelvis.GetZ(), fastest_part,
                                 fastest / unit, deepest_contact / unit);
                }
                if (corpse.powered) { ++awake; continue; }
                if (corpse.awake_steps > settle_steps) {
                    // Still twitching after a few seconds but going nowhere: calm it
                    // down so it can fall asleep. A body that is falling or sliding is left alone.
                    float fastest = 0;
                    for (const BodyID body : corpse.bodies)
                        fastest = std::max(fastest, interface.GetLinearVelocity(body).LengthSq());
                    if (fastest < 1.0f)
                        for (const BodyID body : corpse.bodies)
                            interface.SetLinearAndAngularVelocity(body, interface.GetLinearVelocity(body) * .9f,
                                                                  interface.GetAngularVelocity(body) * .9f);
                }
                if (corpse.awake_steps == max_awake_steps) {
                    rest(corpse);   // Time cap: a body that never settles is put to rest.
                    if (log) std::fprintf(stderr, "ragdoll: %u put to rest at the time cap\n", corpse.owner);
                } else if (corpse.awake_steps > max_awake_steps + steps_per_second) {
                    retire(corpse); // It keeps getting disturbed without a new hit: freeze it.
                } else ++awake;
            }
            while (awake > max_awake) {
                Corpse* oldest = nullptr;
                for (auto& corpse : corpses)
                    if (corpse.simulated && corpse.awake && !corpse.powered && (!oldest || corpse.serial < oldest->serial))
                        oldest = &corpse;
                if (!oldest) break;
                rest(*oldest);
                --awake;
            }
        }
        const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        stats.last_step_ms = count ? elapsed / count : 0;
        stats.worst_step_ms = std::max(stats.worst_step_ms, stats.last_step_ms);
    }
    bool busy() const { return physics.GetNumActiveBodies(EBodyType::RigidBody) != 0; }
};

RagdollWorld::RagdollWorld() {
    runtime();
    state_ = std::make_unique<State>();
}

RagdollWorld::~RagdollWorld() {
    auto& s = *state_;
    s.level.cancel = true; // A level left before its collision was needed.
    if (s.level.thread.joinable()) s.level.thread.join();
    for (auto& corpse : s.corpses) s.retire(corpse);
    auto& interface = s.bodies();
    for (auto& [id, prop] : s.props) { interface.RemoveBody(prop.body); interface.DestroyBody(prop.body); }
    if (!s.level_body.IsInvalid()) { interface.RemoveBody(s.level_body); interface.DestroyBody(s.level_body); }
}

void RagdollWorld::load_level(const Level& level, std::span<const std::uint32_t> solid_brushes) {
    auto& s = *state_;
    if (s.level.thread.joinable() || !s.level_body.IsInvalid())
        throw std::logic_error("ragdoll world already has a level");
    if (level.bounds.maximum.z > level.bounds.minimum.z) s.bottom = level.bounds.minimum.z - 200;
    // Copy the planes so the worker never touches the level again.
    std::vector<std::array<double, 4>> planes;
    std::vector<std::uint32_t> first;
    std::vector<std::uint8_t> helper; // Per brush: an invisible helper (no solid contents bit).
    first.reserve(solid_brushes.size() + 1);
    helper.reserve(solid_brushes.size());
    for (const auto index : solid_brushes) {
        const auto& brush = level.brushes.at(index);
        helper.push_back(brush.shader < level.shaders.size() && !(level.shaders[brush.shader].contents & 1u));
        first.push_back(static_cast<std::uint32_t>(planes.size()));
        for (std::uint32_t side = 0; side != brush.side_count; ++side) {
            const auto& plane = level.planes.at(level.brush_sides.at(brush.first_side + side).plane);
            const std::array<double, 4> value{plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
            if (std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]) && std::isfinite(value[3]) &&
                std::find(planes.begin() + first.back(), planes.end(), value) == planes.end())
                planes.push_back(value);
        }
    }
    first.push_back(static_cast<std::uint32_t>(planes.size()));
    s.level.thread = std::thread([job = &s.level, planes = std::move(planes), first = std::move(first), helper = std::move(helper)] {
        const auto begin = std::chrono::steady_clock::now();
        Array<V3> points;
        std::vector<Ref<Shape>> solids, helpers;
        for (std::size_t brush = 0; brush + 1 < first.size(); ++brush) {
            const std::span<const std::array<double, 4>> sides(planes.data() + first[brush], first[brush + 1] - first[brush]);
            if (job->cancel.load(std::memory_order_relaxed)) return;
            if (sides.size() < 4 || sides.size() > 96) { ++job->skipped_sides; continue; }
            brush_points(sides, points);
            if (points.size() < 4) { ++job->skipped_points; continue; }
            // Many-sided rock brushes need a looser hull tolerance than a box does.
            Ref<Shape> built;
            for (const float tolerance : {1.0e-3f, 2.0e-2f, 6.0e-2f}) {
                ConvexHullShapeSettings hull(points, .02f);
                hull.mHullTolerance = tolerance;
                const auto created = hull.Create();
                if (created.HasError()) continue;
                built = created.Get();
                break;
            }
            if (!built) { ++job->skipped_hull; continue; } // Flat or open brushes have no volume to rest on.
            (helper[brush] ? helpers : solids).push_back(built);
        }
        const auto combine = [](const std::vector<Ref<Shape>>& shapes) -> Ref<Shape> {
            if (shapes.size() == 1) return shapes.front();
            if (shapes.empty()) return nullptr;
            StaticCompoundShapeSettings compound;
            for (const auto& shape : shapes) compound.AddShape(V3::sZero(), Quat::sIdentity(), shape);
            const auto created = compound.Create();
            return created.HasError() ? nullptr : created.Get();
        };
        // An invisible helper brush whose top lies within cover_depth of real solid geometry
        // under most of it covers that geometry (a ramp over steps): left out (see cover_depth).
        const Ref<Shape> solid = combine(solids);
        const auto down = [](const Shape& shape, const V3& from, float length) {
            RayCastResult hit;
            if (!shape.CastRay(RayCast(from - shape.GetCenterOfMass(), V3(0, 0, -length)), SubShapeIDCreator(), hit)) return -1.0f;
            return hit.mFraction * length;
        };
        std::vector<Ref<Shape>> kept = solids;
        for (const auto& shape : helpers) {
            unsigned samples = 0, covering = 0;
            if (solid) {
                AABox box = shape->GetLocalBounds();
                box.Translate(shape->GetCenterOfMass());
                const V3 size = box.GetSize();
                for (const float fx : {.2f, .5f, .8f})
                    for (const float fy : {.2f, .5f, .8f}) {
                        const V3 above(box.mMin.GetX() + size.GetX() * fx, box.mMin.GetY() + size.GetY() * fy, box.mMax.GetZ() + .05f);
                        const float to_top = down(*shape, above, size.GetZ() + .1f);
                        if (to_top < 0) continue;
                        ++samples;
                        const float depth = down(*solid, above - V3(0, 0, to_top - unit), cover_depth * unit + unit);
                        if (depth >= 0) ++covering;
                    }
            }
            if (samples >= 3 && covering * 3 >= samples * 2) { ++job->covers; continue; }
            kept.push_back(shape);
        }
        job->hulls = static_cast<unsigned>(kept.size());
        job->shape = combine(kept);
        job->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    });
}

bool RagdollWorld::knows(const Mesh* mesh) const noexcept { return state_->model(mesh) != nullptr; }
bool RagdollWorld::contains(std::uint32_t owner) const noexcept { return state_->find(owner) != nullptr; }
bool RagdollWorld::can_power() const noexcept { return state_->powered_count() < max_awake; }
bool RagdollWorld::powered(std::uint32_t owner) const noexcept {
    const Corpse* corpse = state_->find(owner);
    return corpse && corpse->simulated && corpse->powered;
}
void RagdollWorld::release(std::uint32_t owner) {
    if (Corpse* corpse = state_->find(owner); corpse && corpse->simulated) state_->release(*corpse);
}

bool RagdollWorld::needs_props() const noexcept {
    for (const auto& corpse : state_->corpses) if (corpse.simulated) return true;
    return false;
}

void RagdollWorld::remove(std::uint32_t owner) {
    auto& s = *state_;
    for (auto corpse = s.corpses.begin(); corpse != s.corpses.end(); ++corpse) {
        if (corpse->owner != owner) continue;
        s.retire(*corpse);
        s.corpses.erase(corpse);
        return;
    }
}

bool RagdollWorld::spawn(const RagdollSpawn& request) {
    auto& s = *state_;
    if (!request.mesh || request.pose.size() != request.mesh->bones.size()) return false;
    s.finish_level();
    const Template* model = s.model(request.mesh);
    if (!model) {
        s.templates.push_back(std::make_unique<Template>(build_template(*request.mesh, request.reference)));
        model = s.templates.back().get();
        if (s.log) std::fprintf(stderr, "ragdoll: model with %zu bones -> %zu parts%s\n", request.mesh->bones.size(),
                                model->parts.size(), model->valid ? "" : " (unsupported skeleton)");
    }
    if (!model->valid) return false;
    if (request.powered && s.powered_count() >= max_awake) return false;
    Mat44 world;
    if (!rigid(matrix(request.world), world)) return false;
    const std::size_t parts = model->parts.size(), bones = request.mesh->bones.size();
    const bool moving = request.interval > 1e-4f && request.previous.size() == bones;
    std::vector<Mat44> now(parts), before(parts);
    for (std::size_t p = 0; p != parts; ++p) {
        const auto bone = static_cast<std::size_t>(model->parts[p].bone);
        if (!rigid(world * matrix(request.pose[bone]), now[p])) return false;
        if (!moving || !rigid(world * matrix(request.previous[bone]), before[p])) before[p] = now[p];
    }
    remove(request.owner);
    // A dying clip is authored for flat ground. Where the ground rises (a step, a
    // curb, a chair) parts of the final pose lie inside it. Start the bodies just
    // high enough to be free and let them come down onto the real surface; the
    // drawn body eases from the animated pose to the simulated one (see pose()).
    // The game's own sweeps start inside a prop's box without being stopped, so a
    // dying clip can end inside a chair, a crate or a large hollow model. A solid
    // box would squeeze the body out through the floor. Such props stay passable
    // for this corpse, as they are for the original frozen body.
    // Such a volume holds the actor from its feet up to the centre of its hull: the
    // game ignores it under them. A rock or a step that the hull only cuts into
    // (the centre inside it but not the feet, or the other way round) stays solid,
    // so a body falls onto it, never through it or out of it.
    if (request.standing && s.level_shape) {
        const SpecifiedObjectLayerFilter level(layer_level);
        const V3 centre = V3(request.standing->x, request.standing->y, request.standing->z) * unit;
        const bool sized = request.hull.maximum.z > request.hull.minimum.z;
        const V3 feet = V3(request.standing->x, request.standing->y, request.standing->z + request.hull.minimum.z + 1) * unit;
        AllHitCollisionCollector<CollidePointCollector> collector;
        s.physics.GetNarrowPhaseQuery().CollidePoint(RVec3(centre), collector, {}, level);
        for (const auto& hit : collector.mHits) {
            SubShapeID remainder;
            const Shape* brush = s.level_shape->GetLeafShape(hit.mSubShapeID2, remainder);
            if (!brush || s.is_open(brush)) continue;
            bool holds = true;
            if (sized) {
                AnyHitCollisionCollector<CollidePointCollector> inside;
                brush->CollidePoint(feet - brush->GetCenterOfMass(), SubShapeIDCreator(), inside);
                holds = inside.HadHit();
            }
            AABox box = brush->GetLocalBounds();
            box.Translate(brush->GetCenterOfMass());
            if (s.log)
                std::fprintf(stderr, "ragdoll: a level brush around actor %u is %s (brush %.0f,%.0f,%.0f .. %.0f,%.0f,%.0f)\n",
                             request.owner, holds ? "open space" : "solid: it holds the hull centre but not the feet",
                             box.mMin.GetX() / unit, box.mMin.GetY() / unit, box.mMin.GetZ() / unit,
                             box.mMax.GetX() / unit, box.mMax.GetY() / unit, box.mMax.GetZ() / unit);
            if (holds) s.open.push_back(brush);
        }
    }
    std::vector<BodyID> passable;
    {
        const SpecifiedObjectLayerFilter props(layer_prop);
        const CollideShapeSettings settings;
        for (std::size_t p = 0; p != parts; ++p) {
            const auto& shape = model->parts[p].shape;
            const RMat44 centre = Mat44::sRotationTranslation(now[p].GetQuaternion().Normalized(), now[p].GetTranslation() * unit) *
                                  Mat44::sTranslation(shape->GetCenterOfMass());
            AllHitCollisionCollector<CollideShapeCollector> collector;
            s.physics.GetNarrowPhaseQuery().CollideShape(shape, V3::sReplicate(1), centre, settings, RVec3::sZero(), collector, {}, props);
            for (const auto& hit : collector.mHits)
                if (hit.mPenetrationDepth > 2.5f * unit && std::find(passable.begin(), passable.end(), hit.mBodyID2) == passable.end())
                    passable.push_back(hit.mBodyID2);
        }
    }
    float lift = 0;
    {
        // A powered body starts from the standing frame of the clip. The game can leave an
        // actor standing with its feet sunk into a brush it ignores (the top of a wall, a
        // kerb): the solver would squeeze such legs out sideways, over the edge. It starts
        // on top instead. A foot a little inside a slope is left to the solver.
        const SpecifiedObjectLayerFilter solid(layer_level);
        const CollideShapeSettings settings;
        const auto deepest = [&](float raised) {
            float worst = 0;
            for (std::size_t p = 0; p != parts; ++p) {
                const auto& shape = model->parts[p].shape;
                const RMat44 centre = Mat44::sRotationTranslation(now[p].GetQuaternion().Normalized(),
                    (now[p].GetTranslation() + V3(0, 0, raised)) * unit) * Mat44::sTranslation(shape->GetCenterOfMass());
                ClosestHitCollisionCollector<CollideShapeCollector> collector;
                s.physics.GetNarrowPhaseQuery().CollideShape(shape, V3::sReplicate(1), centre, settings, RVec3::sZero(),
                                                             collector, {}, solid, {}, s.open_queries);
                if (collector.HadHit()) worst = std::max(worst, collector.mHit.mPenetrationDepth);
            }
            return worst;
        };
        const float tolerance = (request.powered ? 4.0f : 1.5f) * unit;
        float limit = max_lift;
        if (request.standing)
            limit = std::clamp(request.standing->z + lift_over_standing - now[0].GetTranslation().GetZ(), max_lift, max_buried_lift);
        // A powered body is lifted only when the actor's feet themselves stand sunk into the top
        // of a brush, at most `max_feet_sink` deep. A seated or kneeling actor whose legs reach
        // into a desk or a crate keeps its place.
        bool feet_inside = !request.powered;
        if (request.powered && request.standing && request.hull.maximum.z > request.hull.minimum.z) {
            const float base = request.standing->z + request.hull.minimum.z;
            // Well above the hull's base: a hull a unit or two into the floor is not "inside".
            const V3 feet = V3(request.standing->x, request.standing->y, base + 8) * unit;
            AllHitCollisionCollector<CollidePointCollector> inside;
            s.physics.GetNarrowPhaseQuery().CollidePoint(RVec3(feet), inside, {}, solid, {}, s.open_queries);
            for (const auto& hit : inside.mHits) {
                SubShapeID remainder;
                const Shape* brush = s.level_shape->GetLeafShape(hit.mSubShapeID2, remainder);
                if (!brush) continue;
                const float top = (brush->GetLocalBounds().mMax.GetZ() + brush->GetCenterOfMass().GetZ()) / unit;
                if (s.log) std::fprintf(stderr, "ragdoll: %u feet %.0f units into a brush\n", request.owner, top - base);
                feet_inside |= top - base <= max_feet_sink;
            }
        }
        if (const float buried = feet_inside ? deepest(0) : 0.0f; buried > tolerance) {
            for (lift = 2; lift <= limit; lift += 2)
                if (deepest(lift) <= tolerance) break;
            if (lift > limit) lift = 0; // Inside a wall rather than a floor: the solver pushes it out sideways.
            if (s.log) std::fprintf(stderr, "ragdoll: %u buried %.1f units, lifted %.0f (limit %.0f)\n", request.owner,
                                    buried / unit, lift, limit);
        }
        if (lift > 0) {
            const V3 raise(0, 0, lift);
            world.SetTranslation(world.GetTranslation() + raise);
            for (std::size_t p = 0; p != parts; ++p) {
                now[p].SetTranslation(now[p].GetTranslation() + raise);
                before[p].SetTranslation(before[p].GetTranslation() + raise);
            }
        }
    }
    // No floor under the body (a hole in the level's collision, or the void beside it): it
    // keeps the original frozen pose rather than falling out of the world.
    const V3 base = request.standing ? V3(request.standing->x, request.standing->y, request.standing->z) * unit
                                     : now[0].GetTranslation() * unit;
    const float drop = s.drop_around(base);
    if (std::isnan(drop)) {
        if (s.log) std::fprintf(stderr, "ragdoll: %u has no floor within %.0f units below: keeps its pose\n", request.owner, floor_search);
        return false;
    }
    const float speed_limit = std::clamp(std::sqrt(2 * gravity * (drop * unit + 1.0f)), min_speed_limit, max_speed_limit);
    if (s.log) std::fprintf(stderr, "ragdoll: %u deepest drop around %.0f units, speed limit %.1f m/s\n", request.owner, drop, speed_limit);
    // Keep the simulation bounded: the corpse at rest the longest keeps its pose and leaves.
    unsigned simulated = 0;
    for (const auto& corpse : s.corpses) simulated += corpse.simulated;
    while (simulated >= max_simulated) {
        Corpse* oldest = nullptr;
        for (auto& corpse : s.corpses)
            if (corpse.simulated && !corpse.powered && (!oldest || corpse.serial < oldest->serial)) oldest = &corpse;
        if (!oldest) break;
        s.retire(*oldest);
        --simulated;
    }

    // Jointed parts never collide with each other. Neither do parts that touch in
    // the standing pose (the two thighs, a hand beside a hip) or in the pose the
    // animation ended in (an arm under the back): pushing those apart would throw
    // the body about or press it into the floor.
    Ref<GroupFilterTable> filter = new GroupFilterTable(static_cast<uint>(parts));
    for (std::size_t a = 0; a != parts; ++a)
        for (std::size_t b = a + 1; b != parts; ++b)
            if (!model->apart[a * parts + b] || touching(model->parts[a], now[a], model->parts[b], now[b]))
                filter->DisableCollision(static_cast<uint>(a), static_cast<uint>(b));
    Corpse corpse;
    corpse.owner = request.owner;
    corpse.model = model;
    corpse.serial = ++s.serial;
    corpse.bodies.reserve(parts);
    corpse.joint.assign(parts, -1);
    corpse.position.resize(parts); corpse.rotation.resize(parts);
    auto& interface = s.bodies();
    const auto& lock = s.physics.GetBodyLockInterfaceNoLock();
    for (std::size_t p = 0; p != parts; ++p) {
        const auto& part = model->parts[p];
        const Quat rotation = now[p].GetQuaternion().Normalized();
        BodyCreationSettings settings(part.shape, RVec3(now[p].GetTranslation() * unit), rotation, EMotionType::Dynamic, layer_corpse);
        settings.mMotionQuality = EMotionQuality::LinearCast;   // Thin limbs must not pass through floors.
        settings.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = part.mass;
        // On the ground or a prop each part has its own friction (Contacts::touch).
        settings.mFriction = part.role == Role::foot ? foot_friction : ground_friction;
        settings.mRestitution = 0;
        settings.mLinearDamping = .05f; // Air barely slows a falling body.
        settings.mAngularDamping = .55f;
        settings.mMaxLinearVelocity = speed_limit;
        settings.mMaxAngularVelocity = 20;
        settings.mCollisionGroup = CollisionGroup(filter, request.owner, static_cast<CollisionGroup::SubGroupID>(p));
        settings.mUserData = request.owner;
        settings.mAllowSleeping = !request.powered; // A dying body moves with its clip even when it pauses.
        const BodyID body = interface.CreateAndAddBody(settings, EActivation::Activate);
        if (body.IsInvalid()) {
            for (const BodyID created : corpse.bodies) { interface.RemoveBody(created); interface.DestroyBody(created); }
            return false;
        }
        corpse.bodies.push_back(body);
        corpse.position[p] = now[p].GetTranslation();
        corpse.rotation[p] = rotation;
        if (moving) {
            // Carry the motion of the last animation frames into the body.
            const Quat previous = before[p].GetQuaternion().Normalized();
            Quat delta = rotation * previous.Conjugated();
            if (delta.GetW() < 0) delta = -delta;
            V3 axis; float angle;
            delta.GetAxisAngle(axis, angle);
            V3 angular = axis * (angle / request.interval);
            if (angular.Length() > 12) angular = angular.Normalized() * 12;
            V3 linear = (now[p].GetTranslation() - before[p].GetTranslation()) * (unit / request.interval);
            linear += angular.Cross(rotation * part.shape->GetCenterOfMass());
            if (linear.Length() > 8) linear = linear.Normalized() * 8;
            if (!linear.IsNaN() && !angular.IsNaN()) interface.SetLinearAndAngularVelocity(body, linear, angular);
            if (s.log > 1)
                std::fprintf(stderr, "ragdoll: %u part %zu start velocity %.0f %.0f %.0f u/s spin %.1f rad/s\n", request.owner, p,
                             linear.GetX() / unit, linear.GetY() / unit, linear.GetZ() / unit, angular.Length());
        }
    }
    for (std::size_t p = 0; p != parts; ++p) {
        const auto& part = model->parts[p];
        if (part.parent < 0) continue;
        const auto parent = static_cast<std::size_t>(part.parent);
        Body* first = lock.TryGetBody(corpse.bodies[parent]);
        Body* second = lock.TryGetBody(corpse.bodies[p]);
        const auto& joint = part.joint;
        const RVec3 anchor(now[p].GetTranslation() * unit);
        const V3 axis1 = now[parent].Multiply3x3(joint.axis_parent), side1 = now[parent].Multiply3x3(joint.side_parent);
        const V3 axis2 = now[p].Multiply3x3(joint.axis_child), side2 = now[p].Multiply3x3(joint.side_child);
        Ref<Constraint> constraint;
        // Limits are widened to hold the pose the animation ended in, so that a
        // limb beyond its usual range is not snapped back at the hand-off.
        if (joint.hinge) {
            HingeConstraintSettings settings;
            settings.mSpace = EConstraintSpace::WorldSpace;
            settings.mPoint1 = settings.mPoint2 = anchor;
            settings.mHingeAxis1 = axis1; settings.mNormalAxis1 = side1;
            settings.mHingeAxis2 = axis2; settings.mNormalAxis2 = side2;
            const float angle = std::atan2(side1.Cross(side2).Dot(axis1), side1.Dot(side2));
            settings.mLimitsMin = std::clamp(std::min(joint.minimum, angle - 2 * degrees), -JPH_PI, 0.0f);
            settings.mLimitsMax = std::clamp(std::max(joint.maximum, angle + 2 * degrees), 0.0f, JPH_PI);
            settings.mMaxFrictionTorque = joint.friction;
            settings.mMotorSettings = MotorSettings(10, 1);
            constraint = settings.Create(*first, *second);
        } else {
            SwingTwistConstraintSettings settings;
            settings.mSpace = EConstraintSpace::WorldSpace;
            settings.mPosition1 = settings.mPosition2 = anchor;
            settings.mTwistAxis1 = axis1; settings.mPlaneAxis1 = side1;
            settings.mTwistAxis2 = axis2; settings.mPlaneAxis2 = side2;
            const auto frame = [](Vec3Arg twist, Vec3Arg plane) {
                return Mat44(Vec4(twist, 0), Vec4(plane.Cross(twist), 0), Vec4(plane, 0), Vec4(0, 0, 0, 1)).GetQuaternion();
            };
            Quat relative = frame(axis1, side1).Conjugated() * frame(axis2, side2);
            if (relative.GetW() < 0) relative = -relative;
            Quat swing, twist;
            relative.GetSwingTwist(swing, twist);
            float normal = joint.normal_cone, plane = joint.plane_cone;
            const float sine_plane = std::sin(plane * .5f), sine_normal = std::sin(normal * .5f);
            const float reach = std::sqrt(Square(swing.GetY() / sine_plane) + Square(swing.GetZ() / sine_normal));
            if (reach > .97f) {
                const float grow = reach / .97f;
                plane = 2 * std::asin(std::min(.9995f, sine_plane * grow));
                normal = 2 * std::asin(std::min(.9995f, sine_normal * grow));
            }
            const float turned = 2 * std::atan2(twist.GetX(), twist.GetW());
            settings.mNormalHalfConeAngle = normal;
            settings.mPlaneHalfConeAngle = plane;
            settings.mTwistMinAngle = std::clamp(std::min(joint.minimum, turned - 3 * degrees), -JPH_PI, 0.0f);
            settings.mTwistMaxAngle = std::clamp(std::max(joint.maximum, turned + 3 * degrees), 0.0f, JPH_PI);
            settings.mMaxFrictionTorque = joint.friction;
            settings.mSwingMotorSettings = settings.mTwistMotorSettings = MotorSettings(10, 1);
            constraint = settings.Create(*first, *second);
        }
        s.physics.AddConstraint(constraint);
        corpse.joint[p] = static_cast<int>(corpse.joints.size());
        corpse.joints.push_back(std::move(constraint));
    }
    for (const auto& part : model->parts) corpse.mass += part.mass;
    corpse.powered = request.powered;
    corpse.target.assign(now.begin(), now.end()); // Hold the first frame until the driver speaks.
    corpse.previous_target = now[0].GetTranslation();
    corpse.has_target = true;
    corpse.weak.assign(parts, 0);
    corpse.previous_position = corpse.position;
    corpse.previous_rotation = corpse.rotation;
    // Bones keep their exact animated shape relative to the body that carries them.
    corpse.attached.resize(bones);
    for (std::size_t j = 0; j != bones; ++j) {
        const auto part = static_cast<std::size_t>(model->bone_part[j]);
        corpse.attached[j] = now[part].InversedRotationTranslation() * (world * matrix(request.pose[j]));
    }
    corpse.start = now[0].GetTranslation() - V3(0, 0, lift);
    corpse.raised = lift;
    corpse.passable = std::move(passable);
    corpse.ease_total = lift > 0 ? std::clamp(static_cast<unsigned>(lift / 2), ease_steps, max_ease_steps) : 0;
    corpse.ease_steps = corpse.ease_total;
    corpse.simulated = corpse.awake = true;
    if (s.log > 2) {
        // How deep the starting pose lies in the level, part by part (the solver pushes it out).
        const SpecifiedObjectLayerFilter solid(layer_level);
        const CollideShapeSettings settings;
        float deepest = 0;
        std::size_t deepest_part = 0;
        for (std::size_t p = 0; p != parts; ++p) {
            const auto& shape = model->parts[p].shape;
            const RMat44 centre = Mat44::sRotationTranslation(now[p].GetQuaternion().Normalized(), now[p].GetTranslation() * unit) *
                                  Mat44::sTranslation(shape->GetCenterOfMass());
            ClosestHitCollisionCollector<CollideShapeCollector> collector;
            s.physics.GetNarrowPhaseQuery().CollideShape(shape, V3::sReplicate(1), centre, settings, RVec3::sZero(),
                                                         collector, {}, solid, {}, s.open_queries);
            if (collector.HadHit() && collector.mHit.mPenetrationDepth > deepest) { deepest = collector.mHit.mPenetrationDepth; deepest_part = p; }
        }
        const V3 pelvis = now[0].GetTranslation();
        std::fprintf(stderr, "rdspawn %u %d %.1f %.1f %.1f %.1f %zu %.1f %zu\n", request.owner, request.powered ? 1 : 0, pelvis.GetX(),
                     pelvis.GetY(), pelvis.GetZ(), deepest / unit, deepest_part, lift, s.open.size());
    }
    s.corpses.push_back(std::move(corpse));
    if (s.log) std::fprintf(stderr, "ragdoll: %u started with %zu bodies%s\n", request.owner, parts, request.powered ? ", powered" : "");
    return true;
}

void RagdollWorld::set_props(std::span<const RagdollProp> props) {
    auto& s = *state_;
    auto& interface = s.bodies();
    ++s.prop_stamp;
    const float seconds = step_seconds * static_cast<float>(std::max(1u, s.pending_prop_steps));
    for (const auto& source : props) {
        Mat44 frame = matrix(source.world);
        if (!finite(frame)) continue;
        const V3 scale(frame.GetAxisX().Length(), frame.GetAxisY().Length(), frame.GetAxisZ().Length());
        Mat44 rotation;
        if (!rigid(frame, rotation)) continue;
        const V3 low(source.bounds.minimum.x, source.bounds.minimum.y, source.bounds.minimum.z);
        const V3 high(source.bounds.maximum.x, source.bounds.maximum.y, source.bounds.maximum.z);
        if (low.IsNaN() || high.IsNaN()) continue;
        const V3 half = V3::sMax((high - low) * .5f * scale * unit, V3::sReplicate(.01f));
        const RVec3 position((frame * ((low + high) * .5f)) * unit);
        const Quat turn = rotation.GetQuaternion().Normalized();
        auto found = s.props.find(source.id);
        if (found == s.props.end()) {
            if (s.props.size() >= 12000) continue;
            BodyCreationSettings settings(new BoxShape(half, std::min(.02f, half.ReduceMin() * .5f)), position, turn,
                                          EMotionType::Kinematic, layer_prop);
            settings.mFriction = .5f;
            settings.mRestitution = 0;
            Prop prop;
            prop.body = interface.CreateAndAddBody(settings, EActivation::DontActivate);
            if (prop.body.IsInvalid()) continue;
            prop.world = source.world; prop.bounds = source.bounds; prop.half = half; prop.stamp = s.prop_stamp;
            s.props.emplace(source.id, prop);
            continue;
        }
        auto& prop = found->second;
        prop.stamp = s.prop_stamp;
        if (!half.IsClose(prop.half, 1e-8f)) {
            interface.SetShape(prop.body, new BoxShape(half, std::min(.02f, half.ReduceMin() * .5f)), false, EActivation::DontActivate);
            prop.half = half;
        }
        if (prop.world != source.world || std::memcmp(&prop.bounds, &source.bounds, sizeof(Bounds)) != 0) {
            const RVec3 current = interface.GetPosition(prop.body);
            // A door sweeps bodies along; a teleported object just appears.
            if ((V3(position - current)).Length() < 1.5f) {
                interface.MoveKinematic(prop.body, position, turn, seconds);
                prop.moving = true;
            } else {
                interface.SetPositionAndRotation(prop.body, position, turn, EActivation::DontActivate);
                interface.SetLinearAndAngularVelocity(prop.body, V3::sZero(), V3::sZero());
                prop.moving = false;
            }
            prop.world = source.world; prop.bounds = source.bounds;
        } else if (prop.moving) {
            interface.SetLinearAndAngularVelocity(prop.body, V3::sZero(), V3::sZero());
            prop.moving = false;
        }
    }
    for (auto prop = s.props.begin(); prop != s.props.end();) {
        if (prop->second.stamp == s.prop_stamp) { ++prop; continue; }
        interface.RemoveBody(prop->second.body);
        interface.DestroyBody(prop->second.body);
        prop = s.props.erase(prop);
    }
    s.stats.props = static_cast<unsigned>(s.props.size());
}

bool RagdollWorld::due(std::uint32_t tick_ms) const noexcept {
    const auto& s = *state_;
    if (!s.clock_started || tick_ms < s.last_tick) return true;
    return std::uint64_t(tick_ms - s.origin_tick) * steps_per_second / 1000 != s.steps_done;
}

unsigned RagdollWorld::advance(std::uint32_t tick_ms, RagdollDriver* driver) {
    auto& s = *state_;
    if (!s.clock_started || tick_ms < s.last_tick) {
        s.clock_started = true;
        s.origin_tick = tick_ms;
        s.steps_done = 0;
    }
    s.last_tick = tick_ms;
    const std::uint64_t elapsed = std::uint64_t(tick_ms - s.origin_tick) * steps_per_second;
    const std::uint64_t due = elapsed / 1000;
    s.alpha = static_cast<float>(elapsed % 1000) * .001f;
    std::uint64_t run = due - s.steps_done;
    s.steps_done = due;
    if (run == 0) return 0;
    // After a long stall, do not replay the lost time.
    const unsigned count = static_cast<unsigned>(std::min<std::uint64_t>(run, 4));
    s.pending_prop_steps = count;
    if (!s.busy()) return 0;
    s.finish_level();
    s.step(count, due - count + 1, driver);
    return count;
}

void RagdollWorld::settle() {
    auto& s = *state_;
    s.finish_level();
    for (auto& corpse : s.corpses) s.release(corpse);
    for (unsigned index = 0; index != max_awake_steps && s.busy(); ++index) s.step(1, s.steps_done, nullptr);
    for (auto& corpse : s.corpses) {
        if (corpse.simulated && corpse.awake) s.rest(corpse);
        corpse.previous_position = corpse.position;
        corpse.previous_rotation = corpse.rotation;
        corpse.awake_steps = 0;
        corpse.ease_steps = 0;
    }
    s.alpha = 1;
}

bool RagdollWorld::pose(std::uint32_t owner, const Matrix& actor_world, std::span<Matrix> model_pose,
                        Matrix& draw_world, pusu::Vec3& travel) {
    auto& s = *state_;
    Corpse* corpse = s.find(owner);
    if (!corpse || model_pose.size() != corpse->attached.size()) return false;
    const float alpha = corpse->awake ? s.alpha : 1.0f;
    const auto place = [&](std::size_t part) {
        const V3 position = corpse->previous_position[part] + (corpse->position[part] - corpse->previous_position[part]) * alpha;
        Quat to = corpse->rotation[part];
        if (corpse->previous_rotation[part].Dot(to) < 0) to = -to;
        const Quat rotation = (corpse->previous_rotation[part] + (to - corpse->previous_rotation[part]) * alpha).Normalized();
        // The lift given at the hand-off fades in over a moment instead of popping:
        // the drawn body starts at the animated place and rises out of the ground smoothly.
        const float left = corpse->awake && corpse->ease_steps ?
            std::clamp((static_cast<float>(corpse->ease_steps) - alpha) / static_cast<float>(corpse->ease_total), 0.0f, 1.0f) : 0.0f;
        return Mat44::sRotationTranslation(rotation, position - V3(0, 0, corpse->raised * left * left * (3 - 2 * left)));
    };
    const V3 moved = place(0).GetTranslation() - corpse->start;
    travel = {moved.GetX(), moved.GetY(), moved.GetZ()};
    draw_world = actor_world;
    draw_world[12] += travel.x; draw_world[13] += travel.y; draw_world[14] += travel.z;
    Mat44 frame;
    if (!rigid(matrix(draw_world), frame)) return false;
    const Mat44 to_model = frame.InversedRotationTranslation();
    const auto& bone_part = corpse->model->bone_part;
    std::array<Mat44, slots.size()> placed;
    for (std::size_t part = 0; part != corpse->position.size(); ++part) placed[part] = to_model * place(part);
    for (std::size_t j = 0; j != model_pose.size(); ++j)
        model_pose[j] = matrix(placed[static_cast<std::size_t>(bone_part[j])] * corpse->attached[j]);
    return true;
}

bool RagdollWorld::shot(pusu::Vec3 origin, pusu::Vec3 direction, float distance, float impulse) {
    auto& s = *state_;
    if (!needs_props() || !(distance > 0) || !std::isfinite(distance)) return false;
    V3 along(direction.x, direction.y, direction.z);
    if (along.IsNaN() || along.LengthSq() < 1e-8f) return false;
    along = along.Normalized();
    const float reach = std::min(distance, 20000.0f) * unit;
    const RRayCast ray(RVec3(V3(origin.x, origin.y, origin.z) * unit), along * reach);
    RayCastResult hit;
    if (!s.physics.GetNarrowPhaseQuery().CastRay(ray, hit, SpecifiedBroadPhaseLayerFilter(broad_moving),
                                                 SpecifiedObjectLayerFilter(layer_corpse)))
        return false;
    auto& interface = s.bodies();
    Corpse* corpse = s.find(static_cast<std::uint32_t>(interface.GetUserData(hit.mBodyID)));
    if (!corpse || !corpse->simulated) return false;
    s.wake(*corpse);
    const float given = std::min(impulse * (corpse->powered ? dying_hit : 1.0f), std::max(0.0f, corpse->jolt) * corpse->mass / 75.0f);
    corpse->jolt -= given * 75.0f / corpse->mass;
    const V3 push = along * given;
    interface.AddImpulse(hit.mBodyID, push, ray.GetPointOnRay(hit.mFraction));
    {
        // The part takes the whole round; the body keeps only a small, level or downward push.
        // The rest is taken back evenly from every part (at its centre of mass), which
        // leaves the turn and the jerk of the hit part as they are.
        const float scale = corpse->mass / 75.0f;
        V3 keep(push.GetX(), push.GetY(), std::min(push.GetZ(), 0.0f));
        const float allowed = std::max(0.0f, corpse->carry) * scale;
        if (keep.Length() > allowed) keep = keep.NormalizedOr(V3::sZero()) * allowed;
        corpse->carry -= keep.Length() / scale;
        const V3 back = keep - push;
        for (std::size_t p = 0; p != corpse->bodies.size(); ++p)
            interface.AddImpulse(corpse->bodies[p], back * (corpse->model->parts[p].mass / corpse->mass));
    }
    if (s.log > 2) {
        const auto part = static_cast<std::size_t>(std::find(corpse->bodies.begin(), corpse->bodies.end(), hit.mBodyID) - corpse->bodies.begin());
        std::fprintf(stderr, "rdimpulse %u shot %zu %.1f %.3f %.3f %.3f %d\n", corpse->owner, part,
                     given, along.GetX(), along.GetY(), along.GetZ(), corpse->powered ? 1 : 0);
    }
    if (corpse->powered) {
        // The part that is hit and the joint above it give way, then the clip pulls them back.
        const auto part = static_cast<std::size_t>(std::find(corpse->bodies.begin(), corpse->bodies.end(), hit.mBodyID) - corpse->bodies.begin());
        if (part < corpse->bodies.size()) {
            corpse->weak[part] = hit_steps;
            if (const int parent = corpse->model->parts[part].parent; parent >= 0)
                corpse->weak[static_cast<std::size_t>(parent)] = std::max(corpse->weak[static_cast<std::size_t>(parent)], hit_steps * 2 / 3);
            corpse->hit = hit_steps;
            const Role role = corpse->model->parts[part].role;
            corpse->trunk = role == Role::pelvis || role == Role::spine || role == Role::chest;
        }
    }
    if (s.log) {
        const auto part = static_cast<std::size_t>(std::find(corpse->bodies.begin(), corpse->bodies.end(), hit.mBodyID) - corpse->bodies.begin());
        const auto& bone = corpse->model->mesh->bones[static_cast<std::size_t>(corpse->model->parts[part].bone)].name;
        std::fprintf(stderr, "ragdoll: %u shot%s in %s, %.0f kg m/s\n", corpse->owner, corpse->powered ? " while dying" : "",
                     bone.c_str(), impulse);
        if (s.log > 1) {
            const V3 at = V3(ray.GetPointOnRay(hit.mFraction)) / unit;
            std::fprintf(stderr, "ragdoll: round from %.1f %.1f %.1f along %.3f %.3f %.3f enters at %.1f %.1f %.1f\n", origin.x, origin.y,
                         origin.z, along.GetX(), along.GetY(), along.GetZ(), at.GetX(), at.GetY(), at.GetZ());
            for (std::size_t p = 0; p != corpse->bodies.size(); ++p) {
                const V3 c = V3(interface.GetCenterOfMassPosition(corpse->bodies[p])) / unit;
                std::fprintf(stderr, "ragdoll:   part %s centre %.1f %.1f %.1f\n",
                             corpse->model->mesh->bones[static_cast<std::size_t>(corpse->model->parts[p].bone)].name.c_str(),
                             c.GetX(), c.GetY(), c.GetZ());
            }
        }
    }
    return true;
}

void RagdollWorld::blast(pusu::Vec3 center, float radius, float speed) {
    auto& s = *state_;
    if (!(radius > 0) || !std::isfinite(radius) || !std::isfinite(speed)) return;
    auto& interface = s.bodies();
    const V3 middle = V3(center.x, center.y, center.z) * unit;
    const float reach = radius * unit;
    for (auto& corpse : s.corpses) {
        if (!corpse.simulated) continue;
        bool pushed = false;
        for (std::size_t part = 0; part != corpse.bodies.size(); ++part) {
            const BodyID body = corpse.bodies[part];
            const V3 offset = V3(interface.GetCenterOfMassPosition(body)) - middle;
            const float range = offset.Length();
            if (range >= reach) continue;
            if (!pushed) { s.wake(corpse); pushed = true; corpse.stagger = stagger_steps; }
            // The same change of speed for every part: the body is thrown, not torn.
            const V3 away = (offset.NormalizedOr(V3::sAxisZ()) + V3(0, 0, .35f)).Normalized();
            interface.AddImpulse(body, away * (speed * (1 - range / reach) * corpse.model->parts[part].mass));
            if (s.log > 2)
                std::fprintf(stderr, "rdimpulse %u blast %zu %.1f %.3f %.3f %.3f %d\n", corpse.owner, part,
                             speed * (1 - range / reach) * corpse.model->parts[part].mass, away.GetX(), away.GetY(), away.GetZ(),
                             corpse.powered ? 1 : 0);
        }
    }
}

RagdollStats RagdollWorld::stats() const {
    auto result = state_->stats;
    result.corpses = static_cast<unsigned>(state_->corpses.size());
    result.simulated = result.awake = result.bodies = 0;
    for (const auto& corpse : state_->corpses) {
        result.simulated += corpse.simulated;
        result.awake += corpse.simulated && corpse.awake;
        result.powered += corpse.simulated && corpse.powered;
        result.bodies += static_cast<unsigned>(corpse.bodies.size());
    }
    return result;
}

} // namespace pusu
