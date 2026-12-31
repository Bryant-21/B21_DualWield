#include "pch.h"
#include "Pose.h"
#include "PoseRules.h"
#include "Shadow.h"

#include "fusionframework/BoneTree.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <numbers>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace dw::pose {
namespace {

using Clock = std::chrono::steady_clock;

// Game units along a barrel from its Weapon bone that two guns keep apart (TurnOut), at least: about a rifle's
// barrel past its grip. A longer gun gives its own length (Reach).
constexpr float kBarrelReach = 25.0F;

// What the game logic asks of an actor's arms; shared by that actor's skeletons.
struct Command {
    std::atomic<bool> lowered{};
    std::atomic<bool> leftOnly{};
    std::atomic<bool> rightOnly{};
    std::atomic<bool> leftReloads{};
    std::atomic<std::uint32_t> kicks{};
    // The left weapon's fire clip for each view (Shots.inc), set with each kick; -1: none.
    std::atomic<std::int32_t> shotThird{ -1 }, shotFirst{ -1 };
    std::atomic<std::uint32_t> steadies{};
    std::atomic<std::uint32_t> slashes{};
    std::atomic<bool> freeArm{};
    std::atomic<bool> bodyBelowHands{};
    std::atomic<bool> ready{};
    std::atomic<float> reach[2]{ kBarrelReach, kBarrelReach };  // right, left
    std::atomic<Casting> casting{};
    std::atomic<std::uint32_t> heavy[2]{};  // right, left (Hips)
    std::atomic<bool> striking{};
};

// A heavy gun in one hand. The game's hip carry is a two-handed one: the chest turned to the right over the gun, and in
// power armor the gun across the chest in a sprint or a relaxed run.
struct Hip {
    std::uint32_t weapon{};
    // Seconds its stance has held it at the hip; from kHipSeconds on it is a hip gun. A launcher never is.
    float seen{};
    // The hand's usual hold at the hip: per bone its place from its own shoulder, with the actor's facing. How far it stands
    // in for a carry across the chest.
    std::vector<Transform> rest;
    float held{};
};

// A bone's part of the arms.
enum Part : std::uint8_t { kNone, kRightArm, kRightUpper, kRightFore, kRightHand, kCollar, kUpper, kFore, kHand };

struct Rig {
    std::uint32_t actor{};
    bool firstPerson{};
    // Indexes into BSFlattenedBoneTree::bone.
    std::int32_t anchor{ -1 };  // Chest (third person) or Camera (first person)
    std::int32_t rightRoot{ -1 }, rightShoulder{ -1 }, rightElbow{ -1 }, rightHand{ -1 }, weaponRight{ -1 };
    std::int32_t leftRoot{ -1 }, leftShoulder{ -1 }, leftElbow{ -1 }, leftHand{ -1 }, weaponLeft{ -1 };
    // Per bone: its right-arm twin when it is a left-arm bone that has one, else -1.
    std::vector<std::int32_t> twin;
    std::vector<Part> part;
    // Per bone: it is SPINE1 or hangs from it; and its share of the chest's turn (TurnChest), below 0: its
    // parent's. Empty: no such spine.
    std::vector<bool> torso;
    std::vector<float> spineTurn;
    std::int32_t pelvis{ -1 };
    // The left hand's own grip: per bone its place in the skeleton's frame, and whether it has one. Empty = the left
    // arm is the right arm's mirror.
    std::vector<Transform> grip;
    std::vector<bool> gripped;
    // Third person: the same bones with the weapon up; empty = `grip` serves both stances.
    std::vector<Transform> ready;
    // A spell hand: its cast clips and, per bone, the bone's column in them (-1: none). Null = the arm stays in its grip.
    const CastArm* casts{};
    std::vector<std::int32_t> column;
    // Per bone: its right twin's column in the view's fire clips (Shots.inc), -1: none.
    std::vector<std::int32_t> shotColumn;
    std::shared_ptr<Command> command;
    // Animated by the hook; each tree is updated by one thread at a time.
    mutable float lower{}, raise{};
    // Third person: how far the raised mirror plane has turned to the barrel (MirrorPlane eases it).
    mutable float barrelShare{};
    // A hand with its own grip, and a mirrored first-person arm: where the right hand rests in the skeleton's frame,
    // followed slowly; its walk and run sway is the right hand's distance from it.
    mutable float swayRest[3]{};
    mutable bool swaySet{};
    // The cast clip playing and the seconds into it; the places shown last frame; the places the last change of clip
    // started from and how far the cross-fade from them has come.
    mutable Clip clip{};
    mutable float clipTime{}, faded{ 1 };
    mutable Casting castingSeen{};
    mutable std::vector<Transform> shown, from;
    mutable std::uint32_t kicksSeen{}, slashesSeen{}, steadiesSeen{};
    mutable Clock::time_point last{}, shotAt{}, slashAt{}, steadyAt{};
    mutable bool rightOnlySeen{};
    // A mirrored left arm: per bone its place in the skeleton's frame before the right gun's last shot.
    mutable std::vector<Transform> still;
    // The left weapon's own fire clip playing (-1: none), started at `shotAt` (it must use its own
    // animations); per bone this frame its world before and after the clip's move, and whether it has them.
    mutable std::int32_t shot{ -1 };
    mutable std::vector<Transform> unshot, shotWorld;
    mutable std::vector<bool> shotDone;
    // The actor's shadow in this view (Shadow.h): its arm this frame; per bone the column of its right twin (Weapon for
    // WeaponLeft) in that arm, for the arm's generation; where the shadow's hand rests (Sway).
    mutable shadow::Arm arm;
    mutable std::uint32_t armGeneration{};
    mutable std::vector<std::int32_t> armColumn;
    // The shadow hand's middle and little fingers, and how far beside its gun's middle they close (SideGrip).
    mutable std::int32_t armFingers[3]{ -1, -1, -1 };
    mutable float sideGrip{};
    // Per left-arm bone its own column (Weapon for WeaponLeft), for a shadow playing "_l" clips; and whether the arm's
    // joints and gun all have one.
    mutable std::vector<std::int32_t> armOwn;
    mutable bool armOwnComplete{};
    mutable float armRest[3]{};
    mutable bool armRestSet{}, armWarned{};
    // An "_l" clip taking the left arm over or handing it back: the arm fades from where it stood (`handShown`, per bone
    // its place in the skeleton's frame); `handRest` is where it stood before the clip.
    mutable LeftArm armSeen{};
    mutable float handFade{ 1 };
    mutable std::vector<Transform> handShown, handFrom, handRest;
    // How far an "_r" clip has taken the right arm off this mod's spacing.
    mutable float rightFree{};
    // How far the left arm takes the right arm's inserted moves (InsertedMoves), and when the left hand last fired, swung
    // or reloaded.
    mutable float follow{};
    mutable Clock::time_point busyAt{};
    mutable Hip hip[2];  // right, left
    // Radians the chest is turned back to face ahead under a hip gun in the right hand.
    mutable float turnedBack{};
};

// The fire clips, tools/shots_from_clips.py.
struct ShotClip {
    std::uint32_t frames{};
    // frames x bones x 9: rotation rows 0 and 1, translation.
    const float* moves{};
    std::string_view folder;
};
// A weapon no subgraph entry fits plays its kind's clip (grips::Name).
struct ShotFallback {
    std::string_view kind;
    std::uint16_t clip{};
};
struct ShotKeyword {
    std::string_view plugin;
    std::uint32_t id{};
};
// Its unsuffixed numbers warn once each (C4305), 245,000 lines that stall the build.
#pragma warning(push)
#pragma warning(disable : 4305)
#include "Shots.inc"
#pragma warning(pop)
struct ShotView {
    std::span<const std::string_view> bones;
    std::span<const ShotClip> clips;
    std::span<const ShotRule> rules;
    std::span<const ShotFallback> fallback;
};
const ShotView kShots[2]{ { kShotBonesThird, kShotClipsThird, kShotRulesThird, kShotFallbackThird },
    { kShotBonesFirst, kShotClipsFirst, kShotRulesFirst, kShotFallbackFirst } };
// kShotKeywords resolved once game data is ready; null where the plugin is not loaded.
std::vector<RE::BGSKeyword*> shotKeywords;

struct Entry {
    std::shared_ptr<Command> command{ std::make_shared<Command>() };
    const RE::BSFlattenedBoneTree* trees[2]{};
    const Grips* grips{};
};

// `rigs` is read by the scene-graph update (whichever thread runs it); `entries` only under entriesLock.
std::shared_mutex lock;
std::unordered_map<const RE::BSFlattenedBoneTree*, Rig> rigs;
std::atomic<std::uint32_t> rigCount;
std::mutex entriesLock;
std::unordered_map<std::uint32_t, Entry> entries;
std::mutex tuningLock;
Tuning tuning;
// The gun's own left/right axis is its local X (in game: with X the left 10mm is the right one's mirror
// image; Y points it backwards and Z turns it upside down).
constexpr std::uint32_t kWeaponFlip = 0b001;
// A melee weapon is thin along its local Z and strikes along X: turned about X, a left sledge's head faced backwards.
constexpr std::uint32_t kMeleeFlip = 0b100;
// Game units a hand with its own grip sways with the right hand (PoseRules.h Sway).
// shortcut: a guess at a stride's bob, not measured; raise it if the left arm looks stiff while running.
constexpr float kSwayReach = 4.0F;
// Game units beside a gun's middle from which a hand holds it by its side (SideGrip): a fist's own slack is up to 2.5.
constexpr float kSideGripFrom = 4.0F;
constexpr float kRadians = std::numbers::pi_v<float> / 180.0F;

void Store(RE::NiTransform& target, const Transform& transform)
{
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) target.rotate.entry[r][c] = transform.rotate[r][c];
        target.translate[r] = transform.translate[r];
    }
    target.scale = transform.scale;
}

Transform World(const RE::BSFlattenedBoneTree& tree, std::int32_t index)
{
    return From(tree.bone[index].world);
}

Transform ParentWorld(const RE::BSFlattenedBoneTree& tree, const RE::BSFlattenedBoneTree::FlattenedBone& bone)
{
    return From(bone.parent < 0 ? tree.world : tree.bone[bone.parent].world);
}

// This frame's world only. The bone's local stays the animation's, so the engine's next pass starts from it again.
void WriteWorld(RE::BSFlattenedBoneTree::FlattenedBone& bone, const Transform& world)
{
    Store(bone.world, world);
    if (auto* node = bone.node.get()) Store(node->world, world);
}

// The world a node pass from `top` (at `topWorld`) gives `node`, through the nodes between them; none when `node` is not
// under `top`.
std::optional<Transform> WorldBelow(const RE::NiAVObject* node, const RE::NiAVObject* top, const Transform& topWorld)
{
    if (node == top) return topWorld;
    if (!node || !node->parent) return std::nullopt;
    const auto above = WorldBelow(node->parent, top, topWorld);
    return above ? std::optional{ Compose(*above, From(node->local)) } : std::nullopt;
}

// The locals that give `world`, for a node pass that follows. A node another mod put between a bone and its tree parent
// (Tacticool's carriers) gets its world in that pass from the tree parent's: the world it had before is stale.
// `keepInserted`: such nodes keep their move on top of `world` (Tacticool's lowered pose on the right arm).
void WriteLocal(const RE::BSFlattenedBoneTree& tree, RE::BSFlattenedBoneTree::FlattenedBone& bone, const Transform& world, bool keepInserted = false)
{
    const auto parentWorld = ParentWorld(tree, bone);
    const auto local = Relative(parentWorld, world);
    Store(bone.local, local);
    auto* node = bone.node.get();
    if (!node) return;
    if (!node->parent) return Store(node->local, world);
    const auto inPass = WorldBelow(node->parent, bone.parent < 0 ? nullptr : tree.bone[bone.parent].node.get(), parentWorld);
    if (inPass && keepInserted) return Store(node->local, local);
    Store(node->local, Relative(inPass ? *inPass : From(node->parent->world), world));
}

// Per right-arm bone the move of the nodes another mod put between it and its tree parent, their locals composed top
// down (Tacticool's carriers: none while its gun is up, its lowered pose at rest). False when there are none.
bool InsertedMoves(const RE::BSFlattenedBoneTree& tree, const Rig& rig, std::vector<Transform>& moves)
{
    moves.assign(rig.part.size(), {});
    bool any = false;
    for (std::size_t index = 0; index < rig.part.size(); ++index) {
        const auto& bone = tree.bone[index];
        if (rig.part[index] < kRightArm || rig.part[index] > kRightHand || bone.parent < 0 || !bone.node) continue;
        const RE::NiAVObject* top = tree.bone[bone.parent].node.get();
        const RE::NiAVObject* node = bone.node->parent;
        Transform move;
        for (; node && node != top; node = node->parent) move = Compose(From(node->local), move);
        if (node && bone.node->parent != top) moves[index] = move, any = true;
    }
    return any;
}

void Write(const RE::BSFlattenedBoneTree& tree, RE::BSFlattenedBoneTree::FlattenedBone& bone, const Transform& world)
{
    WriteWorld(bone, world);
    WriteLocal(tree, bone, world);
}

void KeepPrevious(RE::NiAVObject& object, std::vector<std::pair<RE::NiAVObject*, RE::NiTransform>>& kept)
{
    kept.emplace_back(&object, object.previousWorld);
    if (auto* node = object.IsNode()) {
        for (auto& child : node->children)
            if (child) KeepPrevious(*child, kept);
    }
}

// A second node pass in one frame. NiAVObject::UpdateWorldData copies world to previousWorld on every call, so after a
// plain second pass the previous world is the engine's own pose of this same frame: the motion vectors then point
// from where the engine had the gun to where it is drawn, and it smears under TAA while standing still (the left
// revolver, in game). Each node keeps the previous world the engine's pass gave it: last frame's.
void SecondPass(RE::NiAVObject& root, RE::NiUpdateData& data, std::uint32_t flags)
{
    std::vector<std::pair<RE::NiAVObject*, RE::NiTransform>> kept;
    KeepPrevious(root, kept);
    root.UpdateDownwardPass(data, flags);
    for (auto& [object, previous] : kept) object->previousWorld = previous;
}

void Subtract(float out[3], const float a[3], const float b[3])
{
    for (std::size_t i = 0; i < 3; ++i) out[i] = a[i] - b[i];
}

// Unit length; false (and untouched) when the vector has no horizontal part to speak of.
bool Level(float vector[3])
{
    const float size = std::hypot(vector[0], vector[1]);
    if (size < 1e-3F) return false;
    vector[0] /= size, vector[1] /= size, vector[2] = 0;
    return true;
}

constexpr float kBarrelTurnSeconds = 0.25F;
// After a left shot or reload the left gun stays up this long before it takes Tacticool's lowered pose again: Tacticool's
// own wait before it lowers a gun at rest.
constexpr float kAtRestSeconds = 3.0F;
// How long a heavy gun's stance has to show it at the hip. A launcher comes past the hip for 0.2 seconds as it is drawn.
constexpr float kHipSeconds = 0.4F;
// The chest's turn follows the animation's this slowly, so a stride still sways it.
constexpr float kTurnBackSeconds = 0.25F;
// How slowly a hand's hold at the hip is learnt: on its way across the chest a gun still points ahead for some frames.
constexpr float kRestSeconds = 1.0F;
// A hip carry's elbow is behind the gun because the chest is turned; turned ahead with it all the way the forearm points
// across the gun, half way it lines up with it.
constexpr float kArmTurnShare = 0.5F;
// How long an arm takes between a hand clip ("_l", "_r") and this mod's own pose.
constexpr float kHandFadeSeconds = 0.2F;

// The plane the right arm is reflected through; its normal points to the actor's right.
// First person: the vertical plane through the camera along the view direction (that skeleton holds both arms to one
// side of the view).
// Third person: the vertical plane through the chest along the right gun's barrel, so both guns point the same way
// however the torso is turned under them (the pistol aim stance turns it well away from the aim line; mirroring through
// the chest's own plane sent the left gun across the body, in game). A barrel that points up or down has
// no such direction, so the plane turns to the body's own facing as the barrel leaves the horizontal.
// `aim`: how far it turns to the barrel at all; 0 is the body's own plane, whatever the right gun does (a hand with its
// own grip is not that gun's mirror; a relaxed gun points wherever its carry has it, a rifle across the chest).
// `barrelFrom`: the Weapon bone the raised plane follows; the right one when null. `elapsed`: seconds since the last frame.
Plane MirrorPlane(const RE::BSFlattenedBoneTree& tree, const Rig& rig, const Tuning& tune, float aim, float elapsed, const Transform* barrelFrom = nullptr)
{
    Plane plane;
    const auto anchor = World(tree, rig.anchor);
    for (std::size_t c = 0; c < 3; ++c) plane.point[c] = anchor.translate[c];
    float* normal = plane.normal;
    // The heading's or the body's right as it is, never told from the side the right collarbone is on: that sits near the
    // middle and crosses it. In first person (a run's sway, FO3's 10mm at rest) KeepApart then pushed the right arm out to
    // the left and the arms crossed, thumbs outward; in third person a lean turned both guns outward (in game).
    if (rig.firstPerson) {
        HeadingRight(RE::PlayerCharacter::GetSingleton()->data.angle.z, normal);
        return plane;
    }
    const auto root = From(tree.world);
    for (std::size_t c = 0; c < 3; ++c) normal[c] = root.rotate[0][c];
    if (!Level(normal)) normal[0] = 1, normal[1] = 0, normal[2] = 0;
    if (aim <= 0) return plane;

    const auto weapon = barrelFrom ? *barrelFrom : World(tree, rig.weaponRight);
    const float* barrel = weapon.rotate[tune.barrelAxis % 3];
    const float level = std::hypot(barrel[0], barrel[1]);
    // Nor has a barrel turned well away from the body's facing: its side below flips across the body's as it passes
    // the perpendicular, and the plane with it (an NPC's left arm jumped 40 units in a frame, in game).
    const float ahead = level > 0 ? (barrel[0] * root.rotate[1][0] + barrel[1] * root.rotate[1][1]) / level : 0.0F;
    const float share = std::clamp((level - 0.3F) / 0.4F, 0.0F, 1.0F) * std::clamp((ahead - 0.3F) / 0.3F, 0.0F, 1.0F);
    // Eased, a full turn in kBarrelTurnSeconds: an NPC's root turning to its aim in one frame, or the shadow's reload
    // swinging its barrel back ahead, snapped it, and the left arm jumped up to 31 units a frame (in game).
    rig.barrelShare += std::clamp(share - rig.barrelShare, -elapsed / kBarrelTurnSeconds, elapsed / kBarrelTurnSeconds);
    const float weight = aim * rig.barrelShare;
    if (weight <= 0) return plane;
    // The barrel's right-hand side, on the same side as the body's.
    float side[3]{ barrel[1] / level, -barrel[0] / level, 0 };
    if (Dot(side, normal) < 0)
        for (auto& value : side) value = -value;
    for (std::size_t c = 0; c < 3; ++c) normal[c] += (side[c] - normal[c]) * weight;
    if (!Level(normal)) std::copy_n(side, 3, normal);
    return plane;
}

// The frame a hand's own grip is kept in. First person: the Camera bone, so the hand follows the view. Third person:
// the chest's place with the actor's own facing; the chest itself turns well away from the aim line in the gun stances.
Transform Frame(const RE::BSFlattenedBoneTree& tree, const Rig& rig)
{
    auto frame = World(tree, rig.anchor);
    if (rig.firstPerson) return frame;
    const auto root = From(tree.world);
    for (std::size_t r = 0; r < 3; ++r) std::copy_n(root.rotate[r], 3, frame.rotate[r]);
    frame.scale = root.scale;
    return frame;
}

// Where a lowered arm hangs from its shoulder: down, a little ahead and out to its own side, clear of the body.
// forward = up x right. `side`: 1 for the right arm, -1 for the left.
void Hang(const float right[3], const Tuning& tune, float side, float direction[3])
{
    const float ahead = std::sin(tune.lowerDegrees * kRadians), out = side * std::sin(tune.lowerOutDegrees * kRadians);
    direction[0] = -right[1] * ahead + right[0] * out;
    direction[1] = right[0] * ahead + right[1] * out;
    direction[2] = -std::sqrt(std::max(0.05F, 1 - ahead * ahead - out * out));
    const float size = Length(direction);
    for (std::size_t c = 0; c < 3; ++c) direction[c] /= size;
}

// Whether this hand holds a gun the game carries at the hip: the hand under the chest, along the chest's own up, and the
// barrel ahead (`settled`: no reload or bash, which can take a launcher there). Told from the pose, as the weapon's
// keywords do not say it: a Broadsider counts as a launcher and is held at the hip, a Cryolator as a hip gun and
// is held like a rifle.
bool AtHip(Hip& hip, std::uint32_t weapon, const Torso& torso, const float chest[3], const Transform& hand, bool ahead, bool settled, float elapsed)
{
    if (std::exchange(hip.weapon, weapon) != weapon) hip = { .weapon = weapon };
    if (!weapon || hip.seen >= kHipSeconds) return weapon != 0;
    float toHand[3];
    Subtract(toHand, hand.translate, chest);
    hip.seen = settled && ahead && Dot(toHand, torso.up) < 0 ? hip.seen + elapsed : 0.0F;
    return false;
}

// The chest turned `angle` to the left, the spine and neck by their shares; the head stays, so the face looks where it did.
// `bend` of it takes the torso's bend along (BendTurn), the rest is about each bone's own length. The right arm hangs
// from its moved shoulder, turned with the chest by kArmTurnShare; the hand and its gun keep their aim. Worlds only, as
// MoveRightArm.
void TurnChest(RE::BSFlattenedBoneTree& tree, const Rig& rig, float angle, float bend)
{
    thread_local std::vector<Transform> before;
    before.resize(rig.torso.size());
    Swing arm, hand;
    for (std::size_t index = 0; index < rig.torso.size(); ++index) {
        if (!rig.torso[index]) continue;
        const auto self = static_cast<std::int32_t>(index);
        auto& bone = tree.bone[index];
        before[index] = World(tree, self);
        auto world = bone.parent >= 0 && rig.torso[bone.parent] ? Compose(World(tree, bone.parent), Relative(before[bone.parent], before[index])) : before[index];
        if (const float share = rig.spineTurn[index]; share >= 0) {
            constexpr float above[3]{ 0, 0, 1 };
            float along[3];
            std::copy_n(before[index].rotate[0], 3, along);
            Turn(along, above, share * bend);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                std::copy_n(before[index].rotate[axis], 3, world.rotate[axis]);
                Turn(world.rotate[axis], above, share * bend);
                Turn(world.rotate[axis], along, share * (angle - bend));
            }
        }
        if (self == rig.rightShoulder) {
            arm.axis[0] = 0, arm.axis[2] = 1;
            arm.angle = angle * kArmTurnShare;
            std::copy_n(before[index].translate, 3, arm.pivot);
            Subtract(arm.shift, world.translate, before[index].translate);
        }
        if (self == rig.rightHand) Subtract(hand.shift, Moved(before[index], arm).translate, before[index].translate);
        if (const auto part = rig.part[index]; part >= kRightUpper && part <= kRightHand) world = Moved(before[index], part == kRightHand ? hand : arm);
        WriteWorld(bone, world);
    }
}

// The node pass that takes what hangs under the moved bones along (`torso`: TurnChest's, else the right arm's). It
// needs their locals to say where they now are: for the length of that pass only. Tacticool's lowered pose stays on top
// of the right arm, as it is without this mod's spacing.
void CarryNodes(RE::BSFlattenedBoneTree& tree, const Rig& rig, bool torso, RE::NiUpdateData& data, std::uint32_t flags)
{
    thread_local std::vector<std::pair<std::int32_t, std::array<RE::NiTransform, 2>>> kept;
    // A bone whose node is under another moved bone's node gets its pass from there.
    thread_local std::vector<bool> under;
    thread_local std::vector<RE::NiAVObject*> tops;
    kept.clear(), tops.clear();
    under.assign(rig.part.size(), false);
    for (std::size_t index = 0; index < rig.part.size(); ++index) {
        const auto self = static_cast<std::int32_t>(index);
        const bool rightArm = rig.part[index] >= kRightArm && rig.part[index] <= kRightHand;
        if (torso ? !rig.torso[index] : !rightArm) continue;
        auto& bone = tree.bone[index];
        auto* node = bone.node.get();
        const bool above = bone.parent >= 0 && under[bone.parent];
        under[index] = above || node;
        if (node && !above) tops.push_back(node);
        kept.push_back({ self, { bone.local, node ? node->local : bone.local } });
        WriteLocal(tree, bone, From(bone.world), rightArm);
    }
    for (auto* node : tops) SecondPass(*node, data, flags);
    for (const auto& [index, locals] : kept) {
        tree.bone[index].local = locals[0];
        if (auto* node = tree.bone[index].node.get()) node->local = locals[1];
    }
}

// Moves the right arm as one rigid piece: worlds only, so nothing builds up frame over frame on a skeleton the engine
// is not animating (the first-person one while the view is third person; its transforms ran off to infinity when the
// locals were written too, in game).
// `from`: kRightArm takes the collarbone along (first person, where no body shows), kRightUpper leaves it on the torso.
void MoveRightArm(RE::BSFlattenedBoneTree& tree, const Rig& rig, const Swing& swing, Part from)
{
    for (std::size_t index = 0; index < rig.part.size(); ++index)
        if (rig.part[index] >= from && rig.part[index] <= kRightHand)
            WriteWorld(tree.bone[index], Moved(World(tree, static_cast<std::int32_t>(index)), swing));
}

// The turn about a right arm's shoulder that takes its gun `gap` clear of the plane along its whole length (TurnOut).
Swing TurnedOut(const Tuning& tune, const Plane& plane, const Transform& shoulder, const Transform& weapon, float reach, float share)
{
    Swing swing;
    swing.axis[0] = 0, swing.axis[2] = 1;
    std::copy_n(shoulder.translate, 3, swing.pivot);
    // Seen from above a negative turn about up goes clockwise: forward to the right.
    if (share > 0)
        swing.angle = -share * TurnOut(weapon.translate, weapon.rotate[tune.barrelAxis % 3], shoulder.translate, plane, reach, tune.gap);
    return swing;
}

// The right arm before it is reflected: lowered for a reload, and (`apart` 0..1: the left arm is its mirror) held clear of
// the centre line, first person by `out` (KeepApart). True when it moved.
bool PlaceRightArm(RE::BSFlattenedBoneTree& tree, const Rig& rig, const Tuning& tune, const Plane& plane, float lowered, float apart, float out)
{
    const float* right = plane.normal;
    const auto shoulder = World(tree, rig.rightShoulder);
    bool moved = false;
    if (rig.firstPerson) {
        const float spread = apart * out;
        if (lowered <= 0 && spread == 0) return false;
        Swing swing;
        for (std::size_t c = 0; c < 3; ++c) swing.shift[c] = right[c] * spread;
        swing.shift[2] -= lowered * tune.lowerDistance;
        MoveRightArm(tree, rig, swing, kRightArm);
        return true;
    }
    if (lowered > 0) {
        // The pistol reload lifts the gun to the face when it starts from the aim stance, so a fixed turn down left
        // both guns raised (in game): the arm is let down to hang, whatever the animation does with it.
        float direction[3];
        Hang(right, tune, 1, direction);
        Swing carry, upper, fore;
        LetDown(shoulder.translate, World(tree, rig.rightElbow).translate, World(tree, rig.rightHand).translate, direction, lowered, carry, upper, fore);
        for (std::size_t index = 0; index < rig.part.size(); ++index) {
            const auto part = rig.part[index];
            if (part < kRightUpper || part > kRightHand) continue;
            const auto carried = Moved(World(tree, static_cast<std::int32_t>(index)), carry);
            WriteWorld(tree.bone[index], Moved(carried, part == kRightUpper ? upper : fore));
        }
        moved = true;
    }
    // Aiming puts the right gun on the centre line, where its reflection would sit inside it, and a rifle carried across
    // the chest points over it, where its reflection would cross it: the arm turns out about the shoulder until the gun
    // is `gap` away. The left arm gets the same turn through the reflection.
    const auto weapon = World(tree, rig.weaponRight);
    if (const auto swing = TurnedOut(tune, plane, shoulder, weapon, rig.command->reach[0].load(std::memory_order_relaxed), apart); swing.angle != 0) {
        MoveRightArm(tree, rig, swing, kRightUpper);
        moved = true;
    }
    return moved;
}

// Nine stored numbers: rotation rows 0 and 1, translation; row 2 is their cross product times `side`.
Transform Unpack(const float* v, float side)
{
    Transform out;
    std::copy_n(v, 3, out.rotate[0]);
    std::copy_n(v + 3, 3, out.rotate[1]);
    out.rotate[2][0] = side * (v[1] * v[5] - v[2] * v[4]);
    out.rotate[2][1] = side * (v[2] * v[3] - v[0] * v[5]);
    out.rotate[2][2] = side * (v[0] * v[4] - v[1] * v[3]);
    std::copy_n(v + 6, 3, out.translate);
    return out;
}

Transform Place(const CastArm& arm, const CastClip& clip, std::uint32_t frame, std::int32_t column)
{
    return Unpack(clip.places + (static_cast<std::size_t>(frame) * arm.bones.size() + static_cast<std::size_t>(column)) * 9, arm.sides[column]);
}

Transform ShotPlace(const ShotClip& clip, std::size_t bones, std::uint32_t frame, std::int32_t column)
{
    return Unpack(clip.moves + (static_cast<std::size_t>(frame) * bones + static_cast<std::size_t>(column)) * 9, 1);
}

// One frame of the spell arm's cast: which clip, how far into it, and the places that gives (`rig.shown`).
void Play(const Rig& rig, float elapsed, float fadeSeconds)
{
    const auto& arm = *rig.casts;
    const auto of = [&](Clip clip) -> const CastClip& { return arm.clips[static_cast<std::size_t>(clip)]; };
    const auto casting = rig.command->casting.load(std::memory_order_relaxed);
    const auto before = std::exchange(rig.castingSeen, casting);
    // A new cast winds up from where the hand is: down at rest, or still up from the cast before.
    bool up = false;
    if (const auto hand = rig.column[rig.leftHand]; casting != before && hand >= 0) {
        const bool stream = casting == Casting::kStream;
        const auto apart = [&](Clip clip) {
            if (!of(clip).frames) return 1.0e9F;
            const auto first = Place(arm, of(clip), 0, hand);
            float sum = 0;
            for (std::size_t c = 0; c < 3; ++c) sum += (first.translate[c] - rig.shown[rig.leftHand].translate[c]) * (first.translate[c] - rig.shown[rig.leftHand].translate[c]);
            return sum;
        };
        up = apart(stream ? Clip::kStreamUp : Clip::kChargeUp) < apart(stream ? Clip::kStreamLow : Clip::kChargeLow);
    }
    const auto next = Follow(rig.clip, At(rig.clipTime, of(rig.clip).frames, of(rig.clip).loop).over, before, casting, up);
    if (next != rig.clip) {
        rig.clip = next;
        rig.clipTime = 0;
        rig.from = rig.shown;
        rig.faded = 0;
    } else rig.clipTime += elapsed;
    rig.faded = fadeSeconds > 0 ? std::min(1.0F, rig.faded + elapsed / fadeSeconds) : 1.0F;
    const auto& clip = of(rig.clip);
    if (!clip.frames) return;
    const auto at = At(rig.clipTime, clip.frames, clip.loop);
    const float in = rig.faded * rig.faded * (3 - 2 * rig.faded);
    for (std::size_t bone = 0; bone < rig.column.size(); ++bone) {
        const auto column = rig.column[bone];
        if (column < 0) continue;
        const auto place = Blend(Place(arm, clip, at.frame, column), Place(arm, clip, at.next, column), at.share);
        rig.shown[bone] = in < 1 ? Blend(rig.from[bone], place, in) : place;
    }
}

// The shadow's column of each left-arm bone's right twin, and of Weapon for WeaponLeft, in `rig.arm`; false while it
// lacks one the fitted arm needs.
bool Columns(const RE::BSFlattenedBoneTree& tree, const Rig& rig)
{
    if (rig.arm.generation != rig.armGeneration || rig.armColumn.size() != rig.twin.size()) {
        rig.armGeneration = rig.arm.generation;
        rig.armColumn.assign(rig.twin.size(), -1);
        rig.armOwn.assign(rig.twin.size(), -1);
        const auto& names = *rig.arm.names;
        const auto column = [&](std::string_view name) {
            const auto found = std::ranges::find(names, name);
            return found == names.end() ? -1 : static_cast<std::int32_t>(found - names.begin());
        };
        for (std::size_t index = 0; index < rig.twin.size(); ++index) {
            if (static_cast<std::int32_t>(index) == rig.weaponLeft) rig.armColumn[index] = rig.armOwn[index] = column("Weapon");
            else if (rig.twin[index] >= 0) {
                rig.armColumn[index] = column(tree.bone[rig.twin[index]].name.c_str());
                rig.armOwn[index] = column(tree.bone[index].name.c_str());
            }
        }
        rig.armFingers[0] = column("RArm_Finger31"), rig.armFingers[1] = column("RArm_Finger33"), rig.armFingers[2] = column("RArm_Finger51");
        rig.sideGrip = 0;
        rig.armOwnComplete = std::ranges::all_of(std::array{ rig.leftShoulder, rig.leftElbow, rig.leftHand, rig.weaponLeft }, [&](std::int32_t bone) { return rig.armOwn[bone] >= 0; });
        rig.armWarned = false;
    }
    for (const auto bone : { rig.leftShoulder, rig.leftElbow, rig.leftHand, rig.weaponLeft }) {
        if (rig.armColumn[bone] >= 0) continue;
        if (!std::exchange(rig.armWarned, true))
            spdlog::warn("pose: {:08X} {} person: the shadow's arm has no twin of {}; the left arm mirrors the right one", rig.actor,
                rig.firstPerson ? "1st" : "3rd", tree.bone[bone].name.c_str());
        return false;
    }
    return true;
}

// How far the shadow's hand closes beside its gun's middle, along the gun's left/right axis. 0 for a grip on the middle,
// which every vanilla weapon has but the minigun's third-person carry (8 units): its rear grip is on one side, and the
// left gun is turned round, not mirrored, so that grip came out 16 units from the mirrored hand. The hand keeps its hold in
// every clip but a reload.
float SideGrip(const Rig& rig, bool reloading)
{
    if (reloading || std::ranges::any_of(rig.armFingers, [](auto column) { return column < 0; })) return rig.sideGrip;
    const auto& weapon = rig.arm.places[rig.armColumn[rig.weaponLeft]];
    float side = 0;
    for (const auto column : rig.armFingers) side += Relative(weapon, rig.arm.places[column]).translate[0] / 3;
    return rig.sideGrip = std::abs(side) > kSideGripFrom ? side : 0.0F;
}

// Runs after the tree's own pass, so every world transform of this frame is final. Parents come before children in
// the bone array, so each arm is rewritten top down.
void Apply(RE::BSFlattenedBoneTree& tree, const Rig& rig, RE::NiUpdateData& data, std::uint32_t flags)
{
    const auto count = static_cast<std::size_t>(tree.boneCount);
    // A rig outlives its tree by at most one tick; a tree of another size is not the one it was built for.
    if (rig.twin.size() != count) return;
    if (!rig.firstPerson && rig.command->bodyBelowHands.load(std::memory_order_relaxed)) return;
    Tuning tune;
    {
        std::scoped_lock guard(tuningLock);
        tune = tuning;
    }
    const auto now = Clock::now();
    const float elapsed = std::clamp(std::chrono::duration<float>(now - rig.last).count(), 0.0F, 0.1F);
    rig.last = now;
    const bool freeArm = tune.pipboy != 2 && rig.command->freeArm.load(std::memory_order_relaxed);
    const bool lowering = tune.hold || rig.command->lowered.load(std::memory_order_relaxed);
    // Third person, a hip gun in the right hand: the chest faces ahead, or the left arm, whose hand belongs beside the
    // left hip, reaches there behind the back from a shoulder that points ahead (a player's picture, two .50 cals).
    const auto facing = From(tree.world);
    const bool striking = rig.command->striking.load(std::memory_order_relaxed);
    const bool settled = !striking && !lowering && !freeArm;
    const auto weaponOf = [&](std::size_t side) { return rig.firstPerson || !tune.hips ? 0U : rig.command->heavy[side].load(std::memory_order_relaxed); };
    const bool rightAhead = PointsAhead(World(tree, rig.weaponRight).rotate[tune.barrelAxis % 3], facing.rotate[1]);
    bool rightHip = false;
    if (!rig.firstPerson) {
        const auto chest = World(tree, rig.anchor);
        const auto torso = TorsoOf(chest.translate, World(tree, rig.leftRoot).translate, World(tree, rig.rightRoot).translate, facing.rotate[0]);
        rightHip = AtHip(rig.hip[0], weaponOf(0), torso, chest.translate, World(tree, rig.rightHand), rightAhead, settled, elapsed);
        float back = 0;
        if (rightHip && !striking && !rig.torso.empty()) {
            const auto hips = World(tree, rig.pelvis);
            back = TurnBack(torso.turn, std::atan2(Dot(hips.rotate[1], facing.rotate[0]), Dot(hips.rotate[1], facing.rotate[1])));
        }
        rig.turnedBack += (back - rig.turnedBack) * std::min(1.0F, elapsed / kTurnBackSeconds);
        if (rig.turnedBack < 0.001F) rig.turnedBack = 0;
        if (rig.turnedBack > 0) TurnChest(tree, rig, rig.turnedBack, BendTurn(torso.up, facing.rotate[0], facing.rotate[1], rig.turnedBack));
    }
    const bool chestTurned = rig.turnedBack > 0;
    if (freeArm) {
        if (chestTurned) CarryNodes(tree, rig, true, data, flags);
        // The left arm is the Pip-Boy's or an item use's animation. The left gun would ride the raised hand in front of
        // the screen or into the stimpak: it gets next to no size for this frame.
        auto* node = tune.pipboy == 0 ? tree.bone[rig.weaponLeft].node.get() : nullptr;
        if (node) {
            const float kept = std::exchange(node->local.scale, 0.001F);
            SecondPass(*node, data, flags);
            node->local.scale = kept;
        }
        return;
    }
    const float step = tune.lowerSeconds > 0 ? elapsed / tune.lowerSeconds : 1.0F;
    // The left gun's own animation: the arm of the actor's shadow, which holds the left gun as a right arm would, is
    // reflected instead of the right arm. It plays the left gun's own shots and reloads and never the right gun's.
    const bool read = !rig.casts && shadow::Read(rig.actor, rig.firstPerson, rig.arm) && Columns(tree, rig);
    // Fists and rippers: the shadow poses the arm only with "_l" clips; without them the arm keeps its grip and swings.
    const bool shadowed = read && (!rig.arm.melee || rig.arm.swings || rig.arm.shown == LeftArm::kOwn);
    const std::uint32_t weaponFlip = shadowed && rig.arm.swings ? kMeleeFlip : kWeaponFlip;
    // The shadow plays an "_l" clip: its own left arm and Weapon bone are the left arm's, unmirrored.
    const bool direct = shadowed && rig.arm.shown == LeftArm::kOwn && rig.armOwnComplete;
    const auto shown = direct ? LeftArm::kOwn : read && rig.arm.shown == LeftArm::kHold ? LeftArm::kHold : LeftArm::kMirror;
    // The right arm plays an "_r" clip: it is not lowered or turned out for the left one, the author placed it.
    const bool rightAuthored = read && rig.arm.rightTwin;
    const float handStep = elapsed / kHandFadeSeconds;
    rig.rightFree = rightAuthored ? std::min(1.0F, rig.rightFree + handStep) : std::max(0.0F, rig.rightFree - handStep);
    if (rig.handShown.size() != count) {
        rig.handShown.assign(count, {});
        rig.handRest.clear();
        rig.armSeen = shown;
        rig.handFade = 1;
    } else if (const auto before = std::exchange(rig.armSeen, shown); before != shown) {
        if (before == LeftArm::kMirror) rig.handRest = rig.handShown;
        rig.handFrom = rig.handShown;
        rig.handFade = 0;
    } else rig.handFade = std::min(1.0F, rig.handFade + handStep);
    const float handIn = rig.handFade * rig.handFade * (3 - 2 * rig.handFade);
    // The right gun's own reload as an "_r" clip: no drop builds up behind it, or it would show when the clip ends.
    const bool rightHeld = rightAuthored && !rig.command->leftOnly.load(std::memory_order_relaxed);
    const bool down = tune.hold || (lowering && !rightHeld);
    rig.lower = down ? std::min(1.0F, rig.lower + step) : std::max(0.0F, rig.lower - step);
    // Each left shot starts its weapon's fire clip again, an automatic weapon's too.
    if (const auto kicks = rig.command->kicks.load(std::memory_order_relaxed); kicks != rig.kicksSeen) {
        rig.kicksSeen = kicks;
        rig.shot = (rig.firstPerson ? rig.command->shotFirst : rig.command->shotThird).load(std::memory_order_relaxed);
        rig.shotAt = rig.busyAt = now;
    }
    if (const auto slashes = rig.command->slashes.load(std::memory_order_relaxed); slashes != rig.slashesSeen) {
        rig.slashesSeen = slashes;
        rig.slashAt = rig.busyAt = now;
    }
    const float slash = SlashCurve(std::chrono::duration<float>(now - rig.slashAt).count(), tune.swingSeconds);
    if (const auto steadies = rig.command->steadies.load(std::memory_order_relaxed); steadies != rig.steadiesSeen) {
        rig.steadiesSeen = steadies;
        rig.steadyAt = now;
    }
    // The right gun's own reload: the left arm keeps its place instead of mirroring it, and eases back after it.
    const bool rightOnly = rig.command->rightOnly.load(std::memory_order_relaxed);
    if (std::exchange(rig.rightOnlySeen, rightOnly) && !rightOnly) rig.steadyAt = now - std::chrono::milliseconds(350);
    // A mirrored arm copies the right gun's recoil too: after a right shot it keeps its place, then eases back.
    const float steady = shadowed ? 0.0F : rightOnly ? 1.0F : SteadyShare(std::chrono::duration<float>(now - rig.steadyAt).count());
    const float lowered = rig.lower * rig.lower * (3 - 2 * rig.lower);  // smoothstep
    // The left gun's own reload: the right arm keeps its animation.
    const bool leftOnly = rig.command->leftOnly.load(std::memory_order_relaxed);
    // The shadow's reload mirrored swings the left gun up across the view; it goes down for it like the right one does,
    // beside the right gun's reload too.
    const bool leftReloads = leftOnly || rig.command->leftReloads.load(std::memory_order_relaxed);
    if (leftReloads) rig.busyAt = now;
    const float leftLowered = rightOnly || direct || (shadowed && !leftReloads) ? 0.0F : lowered;
    const bool up = rig.command->ready.load(std::memory_order_relaxed);
    rig.raise = up ? std::min(1.0F, rig.raise + step) : std::max(0.0F, rig.raise - step);
    const float raised = rig.raise * rig.raise * (3 - 2 * rig.raise);
    // The left hand's spell: the arm plays the cast's own clips, fingers and all, in step with the caster.
    if (rig.casts) Play(rig, elapsed, tune.castSeconds);
    const auto grip = [&](std::size_t bone) {
        if (rig.casts && rig.column[bone] >= 0) return rig.shown[bone];
        if (rig.ready.empty() || raised <= 0) return rig.grip[bone];
        return raised >= 1 ? rig.ready[bone] : Blend(rig.grip[bone], rig.ready[bone], raised);
    };

    const bool own = !rig.grip.empty() && !shadowed;
    // What the left arm is fitted to: the reflected right arm, or the hand's own grip in the skeleton's frame.
    auto frame = Frame(tree, rig);
    // Two guns mirror through the plane along the right barrel only while they are up. A relaxed carry mirrors through
    // the body's own plane, the image of a carry the body does not clip: the barrel's plane put a rifle carried across
    // the chest inside the chest, swinging with the carry's every sway. The shadow's barrel aims
    // where the right one does but never reloads or recoils with it: the right barrel's turns in a third-person reload
    // flipped the left gun with them (in game).
    const auto shadowBarrel = shadowed ? Compose(frame, rig.arm.places[rig.armColumn[rig.weaponLeft]]) : Transform{};
    // A swing turns a melee weapon every way: no plane to follow.
    const auto plane = MirrorPlane(tree, rig, tune, own || (shadowed && rig.arm.swings) ? 0.0F : raised, elapsed, shadowed ? &shadowBarrel : nullptr);
    const float* right = plane.normal;
    // The right hand's walk and run sway, as the animation has it before this mod moves the arm. A grip of its own takes
    // it mirrored (the left baton stood still while running); a mirrored first-person arm strides the
    // same way as the right one (KeepApart). Not a reload drop or a right shot's recoil.
    // `hand` in the frame; returns how far its rest lies across the plane, `out` its sway in world space.
    const auto measure = [&](const Transform& hand, float rest[3], bool& set, float weight, float out[3]) {
        if (!std::exchange(set, true)) std::copy_n(hand.translate, 3, rest);
        Transform bob, still;
        Sway(rest, hand.translate, std::min(1.0F, elapsed / 0.6F), kSwayReach, weight, bob.translate);
        std::copy_n(rest, 3, still.translate);
        Subtract(out, Compose(frame, bob).translate, frame.translate);
        float fromPlane[3];
        Subtract(fromPlane, Compose(frame, still).translate, plane.point);
        return Dot(fromPlane, right);
    };
    float moved[3]{};
    float restAcross = 0;
    if (!rig.casts && (own || rig.firstPerson))
        restAcross = measure(Relative(frame, World(tree, rig.rightHand)), rig.swayRest, rig.swaySet, (1 - lowered) * (1 - steady), moved);
    const float across = Dot(moved, right);
    const auto apart = KeepApart(restAcross, across, tune.spread, tune.gap);
    // How far along `right` the reflected arm is carried. The shadow's arm is not the right arm moved out by `apart`: its
    // reflection keeps its own spacing and strides the way the shadow's hand does.
    float carried = direct ? 0.0F : apart.carry;
    if (shadowed && !direct && rig.firstPerson) {
        float shadowMoved[3]{};
        const float shadowRest = measure(rig.arm.places[rig.armColumn[rig.leftHand]], rig.armRest, rig.armRestSet, 1.0F, shadowMoved);
        const auto spacing = KeepApart(shadowRest, Dot(shadowMoved, right), tune.spread, tune.gap);
        carried = spacing.carry - spacing.out;
    }
    const float spaced = 1 - rig.rightFree * rig.rightFree * (3 - 2 * rig.rightFree);
    // A hip gun's carry across the chest is a two-handed one: the hand keeps its usual hold at the hip through it.
    const auto beside = [&](std::int32_t shoulder) {
        auto place = Frame(tree, rig);
        std::copy_n(World(tree, shoulder).translate, 3, place.translate);
        return place;
    };
    const auto holds = [&](Hip& hip, bool atHip, bool ahead, bool busy) {
        hip.held = std::clamp(hip.held + (atHip && !ahead && !busy ? handStep : -handStep), 0.0F, 1.0F);
        const bool live = atHip && ahead && !busy && hip.held <= 0;
        const float learn = !live ? 0.0F : hip.rest.empty() ? 1.0F : std::min(1.0F, elapsed / kRestSeconds);
        if (live) hip.rest.resize(count);
        return std::pair{ learn, hip.rest.empty() ? 0.0F : hip.held * hip.held * (3 - 2 * hip.held) };
    };
    const auto remember = [](Transform& rest, const Transform& place, float learn) { rest = learn < 1 ? Blend(rest, place, learn) : place; };
    const bool rightBusy = striking || rig.rightFree > 0 || (lowered > 0 && !leftOnly);
    bool rightMoved = spaced > 0 && PlaceRightArm(tree, rig, tune, plane, leftOnly ? 0.0F : lowered, own ? 0.0F : spaced, apart.out);
    if (const auto [learn, held] = holds(rig.hip[0], rightHip, rightAhead, rightBusy); learn > 0 || held > 0) {
        const auto from = beside(rig.rightShoulder);
        for (std::size_t index = 0; index < count; ++index) {
            if (rig.part[index] < kRightUpper || rig.part[index] > kRightHand) continue;
            const auto world = World(tree, static_cast<std::int32_t>(index));
            if (learn > 0) remember(rig.hip[0].rest[index], Relative(from, world), learn);
            else WriteWorld(tree.bone[index], Blend(world, Compose(from, rig.hip[0].rest[index]), held)), rightMoved = true;
        }
    }
    if (chestTurned || rightMoved) CarryNodes(tree, rig, chestTurned, data, flags);
    // Tacticool lowers the right gun at rest by the moves of the nodes it puts between the arm's bones. The left arm takes
    // them mirrored, and leaves them for a left shot or reload, as Tacticool does for the right gun's, and for a hand
    // spell or a left melee weapon on its own animation, which Tacticool does not lower.
    thread_local std::vector<Transform> inserted;
    const bool atRest = !rig.casts && !(read && rig.arm.melee) && std::chrono::duration<float>(now - rig.busyAt).count() >= kAtRestSeconds;
    rig.follow = atRest ? std::min(1.0F, rig.follow + step) : std::max(0.0F, rig.follow - step);
    const float follow = InsertedMoves(tree, rig, inserted) ? rig.follow * rig.follow * (3 - 2 * rig.follow) : 0.0F;

    // Third person, a cast's clips: the arm as it moved from its own shoulder, wherever this body has that shoulder.
    // The real cast leans the body into the throw; beside a weapon the body keeps the weapon's stance.
    const bool fromShoulder = rig.casts && !rig.firstPerson;
    if (fromShoulder) std::copy_n(World(tree, rig.leftShoulder).translate, 3, frame.translate);
    if (rig.still.size() != count) rig.still.assign(count, {});
    // The left weapon's fire clip: its right arm's moves this frame, mirrored, on top of whatever the left arm holds
    // (the mirror or its own grip).
    const ShotClip* shot = nullptr;
    ClipAt shotFrame;
    // The shadow plays the left gun's own fire animation.
    if (shadowed) rig.shot = -1;
    if (rig.shot >= 0) {
        const auto& clip = kShots[rig.firstPerson].clips[static_cast<std::size_t>(rig.shot)];
        shotFrame = At(std::chrono::duration<float>(now - rig.shotAt).count(), clip.frames, clip.frames);
        if (shotFrame.over) rig.shot = -1;
        else shot = &clip;
    }
    const auto shotMove = [&](std::size_t bone) {
        const auto bones = kShots[rig.firstPerson].bones.size();
        const auto column = rig.shotColumn[bone];
        const auto move = Blend(ShotPlace(*shot, bones, shotFrame.frame, column), ShotPlace(*shot, bones, shotFrame.next, column), shotFrame.share);
        return MirrorMove(move, static_cast<std::int32_t>(bone) == rig.weaponLeft ? kWeaponFlip : kArmFlip);
    };
    const auto shoot = [&](std::int32_t bone, const Transform& world) {
        return shot && rig.shotColumn[bone] >= 0 ? Compose(world, shotMove(static_cast<std::size_t>(bone))) : world;
    };
    if (shot) {
        rig.unshot.resize(count);
        rig.shotWorld.resize(count);
        rig.shotDone.assign(count, false);
    }
    // A grip of its own holds still in the frame and takes the right hand's sway, mirrored.
    float sway[3]{};
    if (own)
        for (std::size_t c = 0; c < 3; ++c) sway[c] = moved[c] - 2 * across * right[c];
    // Its shadow holds the left gun at the hip as the right arm does (or would: the right hand can hold a pistol).
    const bool leftAhead = !shadowed || PointsAhead(shadowBarrel.rotate[tune.barrelAxis % 3], facing.rotate[1]);
    bool leftHip = false;
    if (shadowed && !rig.firstPerson && rig.armColumn[rig.leftRoot] >= 0 && rig.armOwn[rig.leftRoot] >= 0 && rig.armOwn[rig.leftShoulder] >= 0) {
        constexpr float chest[3]{}, east[3]{ 1, 0, 0 };
        const auto& places = rig.arm.places;
        const auto torso = TorsoOf(chest, places[rig.armOwn[rig.leftRoot]].translate, places[rig.armColumn[rig.leftRoot]].translate, east);
        leftHip = AtHip(rig.hip[1], weaponOf(1), torso, chest, places[rig.armColumn[rig.leftHand]], leftAhead, settled && !leftReloads, elapsed) && !direct;
    }
    // The shadow's arm is turned out like the right one before it is reflected: it is not the right arm that was.
    Swing turned;
    const float sideGrip = shadowed && !direct && !rig.arm.swings ? SideGrip(rig, leftReloads) : 0.0F;
    if (shadowed && !rig.firstPerson && !rig.arm.swings && !leftHip) {
        auto barrel = shadowBarrel;
        for (std::size_t c = 0; c < 3; ++c) barrel.translate[c] += 2 * sideGrip * barrel.rotate[0][c];
        turned = TurnedOut(tune, plane, Compose(frame, rig.arm.places[rig.armColumn[rig.leftShoulder]]), barrel,
            rig.command->reach[1].load(std::memory_order_relaxed), 1.0F);
    }
    // A melee stance and its swings turn the torso far from the gun stance this body is in (the shoulder up to 38 units
    // off): held to its own place, the hand pulled the elbow straight, bent the wrist back and stopped short of the swing.
    // A hip gun's stance does as well: the arm hangs from its own shoulder, and the hand and its gun keep their aim.
    Swing onto, ontoHand;
    if (shadowed && !direct && !rig.firstPerson && (rig.arm.swings || leftHip) && rig.armOwn[rig.leftShoulder] >= 0) {
        const auto theirs = [&](std::int32_t column) { return Reflect(Compose(frame, rig.arm.places[column]), plane); };
        onto = OntoTorso(theirs(rig.armColumn[rig.leftShoulder]).translate, theirs(rig.armOwn[rig.leftShoulder]).translate,
            World(tree, rig.leftShoulder).translate, World(tree, rig.rightShoulder).translate);
        if (leftHip) {
            onto.angle *= kArmTurnShare;
            const auto place = theirs(rig.armColumn[rig.leftHand]);
            Subtract(ontoHand.shift, Moved(place, onto).translate, place.translate);
        } else ontoHand = onto;
    }
    // Kept apart there from its own shoulder: out until its grip is clear, then turned for a barrel that points inward.
    // Turned alone, a gun held close in a crouch aimed 31 degrees off (in game).
    Swing clear;
    const auto mirror = [&](std::int32_t left, std::int32_t source, std::uint32_t flip) {
        if (direct && rig.armOwn[left] >= 0) return Compose(frame, rig.arm.places[rig.armOwn[left]]);
        const auto column = shadowed ? rig.armColumn[left] : -1;
        auto live = Reflect(column >= 0 ? Moved(Compose(frame, rig.arm.places[column]), turned) : World(tree, source), plane, flip);
        for (std::size_t c = 0; c < 3; ++c) live.translate[c] += carried * right[c];
        if (column >= 0 && left == rig.weaponLeft)
            for (std::size_t c = 0; c < 3; ++c) live.translate[c] -= 2 * sideGrip * live.rotate[0][c];
        live = Moved(Moved(live, rig.part[left] == kHand ? ontoHand : onto), clear);
        Transform out = live;
        if (steady <= 0) rig.still[left] = Relative(frame, live);
        else out = Blend(live, Compose(frame, rig.still[left]), steady);
        return out;
    };
    if (leftHip) {
        auto gun = mirror(rig.weaponLeft, rig.weaponRight, weaponFlip);
        const auto shoulder = World(tree, rig.leftShoulder);
        float fromPlane[3];
        Subtract(fromPlane, gun.translate, plane.point);
        const float out = std::max(0.0F, tune.gap + Dot(fromPlane, right));
        auto outward = plane;
        for (auto& value : outward.normal) value = -value;
        clear.axis[0] = 0, clear.axis[2] = 1;
        for (std::size_t c = 0; c < 3; ++c) {
            clear.shift[c] = -out * right[c];
            clear.pivot[c] = shoulder.translate[c] - clear.shift[c];
            gun.translate[c] += clear.shift[c];
        }
        clear.angle = TurnOut(gun.translate, gun.rotate[tune.barrelAxis % 3], shoulder.translate, outward, rig.command->reach[1].load(std::memory_order_relaxed), tune.gap);
    }
    const auto goal = [&](std::int32_t left, std::int32_t rightTwin) {
        return shoot(left, own ? Compose(frame, grip(left)) : mirror(left, rightTwin, kArmFlip));
    };
    const auto shoulderMirror = goal(rig.leftShoulder, rig.rightShoulder);
    const auto elbowMirror = goal(rig.leftElbow, rig.rightElbow);
    const auto handMirror = goal(rig.leftHand, rig.rightHand);
    // First person takes that whole, collarbone included. Third person keeps the left shoulder where the torso has it
    // and fits the arm between it and that hand: upper arm and forearm each turn as one piece, the hand and what it
    // holds keep their place exactly.
    Swing upper, fore, hand;
    float elbow[3];
    std::copy_n(elbowMirror.translate, 3, elbow);
    if (!rig.firstPerson) {
        const auto shoulder = World(tree, rig.leftShoulder);
        float upperBone[3], foreBone[3], reached[3], upperNow[3], foreNow[3], target[3];
        Subtract(upperBone, elbowMirror.translate, shoulderMirror.translate);
        Subtract(foreBone, handMirror.translate, elbowMirror.translate);
        std::copy_n(handMirror.translate, 3, target);
        for (std::size_t c = 0; c < 3; ++c) target[c] += sway[c];
        // A grip of its own can put the hand on the body's centre line (a pistol aimed down its sights), inside the
        // right weapon: like a mirrored gun it keeps `gap` to the left.
        if (own && !fromShoulder) {
            float out[3];
            Subtract(out, target, plane.point);
            if (const float side = Dot(out, right); side > -tune.gap)
                for (std::size_t c = 0; c < 3; ++c) target[c] -= right[c] * (side + tune.gap);
        }
        // A mirrored arm goes down with the right one. One with its own grip is let down here.
        const bool letDown = (own || leftReloads) && leftLowered > 0;
        if (letDown) {
            float direction[3];
            Hang(right, tune, -1, direction);
            const float length = (Length(upperBone) + Length(foreBone)) * 0.95F;
            for (std::size_t c = 0; c < 3; ++c) target[c] += (shoulder.translate[c] + direction[c] * length - target[c]) * leftLowered;
        }
        Reach(shoulder.translate, target, elbowMirror.translate, Length(upperBone), Length(foreBone), elbow, reached);
        Subtract(upperNow, elbow, shoulder.translate);
        Subtract(foreNow, reached, elbow);
        TurnTo(upper, upperBone, upperNow);
        TurnTo(fore, foreBone, foreNow);
        for (std::size_t c = 0; c < 3; ++c) {
            upper.pivot[c] = shoulderMirror.translate[c];
            upper.shift[c] = shoulder.translate[c] - shoulderMirror.translate[c];
            fore.pivot[c] = elbowMirror.translate[c];
            fore.shift[c] = elbow[c] - elbowMirror.translate[c];
            hand.shift[c] = reached[c] - handMirror.translate[c];
        }
        if (letDown) {
            // The hand goes down with the forearm instead of keeping its aim.
            std::copy_n(fore.axis, 3, hand.axis);
            std::copy_n(handMirror.translate, 3, hand.pivot);
            hand.angle = fore.angle * leftLowered;
        }
    }

    // The whole left arm turned about its shoulder, up for a positive angle, and moved forward.
    const auto arm = [&](float angle, float reach) {
        Swing swing;
        const float forward[3]{ -right[1], right[0], 0 };
        const auto pivot = rig.firstPerson ? shoulderMirror : World(tree, rig.leftShoulder);
        for (std::size_t c = 0; c < 3; ++c) {
            swing.axis[c] = right[c];
            swing.pivot[c] = pivot.translate[c];
            swing.shift[c] = forward[c] * reach;
        }
        swing.angle = angle;
        return swing;
    };
    // The left hand's melee swing: up, then down through with a reach forward.
    const Swing strike = arm(-slash * tune.swingDegrees * kRadians, std::max(0.0F, slash) * tune.swingReach);

    const bool leftBusy = striking || slash != 0 || leftLowered > 0 || handIn < 1 || shown != LeftArm::kMirror;
    const auto [leftLearn, leftHeld] = holds(rig.hip[1], leftHip, leftAhead, leftBusy);
    const auto leftFrom = beside(rig.leftShoulder);

    // The locals hold for the node pass below only, as the right arm's: Tacticool reads the arm nodes' locals as the
    // animation left them and made NaN of the ones kept from our pose, which hid both guns (in game 2026-12-19).
    thread_local std::vector<std::pair<RE::BSFlattenedBoneTree::FlattenedBone*, std::array<RE::NiTransform, 2>>> kept;
    kept.clear();
    // Per bone its world before the right arm's inserted moves (Carried), and whether it has one.
    thread_local std::vector<Transform> bare;
    thread_local std::vector<bool> hasBare;
    if (follow > 0) bare.resize(count), hasBare.assign(count, false);
    for (std::size_t index = 0; index < count; ++index) {
        const auto part = rig.part[index];
        if (part < kCollar || (part == kCollar && !rig.firstPerson)) continue;
        auto& bone = tree.bone[index];
        Transform world;
        if (own && rig.gripped[index]) {
            world = Compose(frame, grip(index));
            if (rig.firstPerson)
                for (std::size_t c = 0; c < 3; ++c) world.translate[c] += sway[c];
        } else if (!own && static_cast<std::int32_t>(index) == rig.weaponLeft) world = mirror(rig.weaponLeft, rig.weaponRight, weaponFlip);
        else if (!own && rig.twin[index] >= 0) world = mirror(static_cast<std::int32_t>(index), rig.twin[index], kArmFlip);
        // A left-arm bone without a place of its own (the Pip-Boy's) keeps its place on its moved parent, and its own local.
        else {
            WriteWorld(bone, Compose(ParentWorld(tree, bone), From(bone.node ? bone.node->local : bone.local)));
            rig.handShown[index] = Relative(frame, World(tree, static_cast<std::int32_t>(index)));
            continue;
        }
        if (shot) {
            rig.unshot[index] = world;
            if (rig.shotColumn[index] >= 0) world = Compose(world, shotMove(index));
            // A bone the clip lacks (the _skin helpers) rides its parent's move.
            else if (const auto parent = bone.parent; parent >= 0 && rig.shotDone[parent])
                world = Compose(rig.shotWorld[parent], Relative(rig.unshot[parent], world));
            rig.shotWorld[index] = world;
            rig.shotDone[index] = true;
        }
        // First person: down below the view with the right arm, or alone for the left gun's own reload.
        if (rig.firstPerson && (own || leftReloads)) world.translate[2] -= leftLowered * tune.lowerDistance;
        if (!rig.firstPerson) world = Moved(world, part == kUpper ? upper : part == kFore ? fore : hand);
        if (slash != 0 && part >= kUpper) world = Moved(world, strike);
        if (leftLearn > 0) remember(rig.hip[1].rest[index], Relative(leftFrom, world), leftLearn);
        else if (leftHeld > 0 && part >= kUpper) world = Blend(world, Compose(leftFrom, rig.hip[1].rest[index]), leftHeld);
        if (shown == LeftArm::kHold && !rig.handRest.empty()) world = Compose(frame, rig.handRest[index]);
        if (handIn < 1) world = Blend(Compose(frame, rig.handFrom[index]), world, handIn);
        rig.handShown[index] = Relative(frame, world);
        if (follow > 0) {
            const auto parent = bone.parent;
            const bool under = parent >= 0 && hasBare[parent];
            const auto before = under ? bare[parent] : ParentWorld(tree, bone);
            const auto twin = static_cast<std::int32_t>(index) == rig.weaponLeft ? rig.weaponRight : rig.twin[index];
            bare[index] = world;
            hasBare[index] = true;
            world = Carried(before, under ? World(tree, parent) : before, twin >= 0 ? Blend({}, MirrorMove(inserted[twin], kArmFlip), follow) : Transform{}, world);
        }
        kept.push_back({ &bone, { bone.local, bone.node ? bone.node->local : bone.local } });
        Write(tree, bone, world);
    }
    // What hangs under the arm's nodes (the left gun, the Pip-Boy) takes its world from them in a node pass.
    if (auto* root = tree.bone[rig.leftRoot].node.get()) SecondPass(*root, data, flags);
    for (auto& [bone, locals] : kept) {
        bone->local = locals[0];
        if (auto* node = bone->node.get()) node->local = locals[1];
    }
}

// Test aid (Record): the left arm of one skeleton, frame by frame, as it stands after this mod's pose.
struct Recording {
    const RE::BSFlattenedBoneTree* tree{};
    Rig rig;
    std::vector<std::int32_t> bones;
    std::string label;
    Clock::time_point start{ Clock::now() };
    float seconds{}, last{ -1 };
    // Per frame: seconds since the start, the mark, then each bone's place (13 numbers).
    std::vector<float> rows;
};
std::mutex recordLock;
std::unique_ptr<Recording> recording;
std::atomic<bool> recordOn;
std::atomic<std::int32_t> recordMark;

void Sample(const RE::BSFlattenedBoneTree& tree)
{
    std::scoped_lock guard(recordLock);
    if (!recording || recording->tree != &tree) return;
    auto& made = *recording;
    const float time = std::chrono::duration<float>(Clock::now() - made.start).count();
    // One frame's passes come within a millisecond of each other: the first has the frame.
    if (time <= made.seconds && time - made.last >= 0.002F) {
        made.last = time;
        made.rows.push_back(time);
        made.rows.push_back(static_cast<float>(recordMark.load(std::memory_order_relaxed)));
        const auto frame = Frame(tree, made.rig);
        for (const auto bone : made.bones) {
            const auto place = Relative(frame, World(tree, bone));
            for (const auto& row : place.rotate) made.rows.insert(made.rows.end(), row, row + 3);
            made.rows.insert(made.rows.end(), place.translate, place.translate + 3);
            made.rows.push_back(place.scale);
        }
    }
    if (time <= made.seconds) return;
    std::string names;
    for (const auto bone : made.bones) names += std::format(" {}", tree.bone[bone].name.c_str());
    spdlog::info("track: begin {} {}{}", made.label, made.rig.firstPerson ? "first" : "third", names);
    const std::size_t width = 2 + made.bones.size() * 13;
    for (std::size_t at = 0; at + width <= made.rows.size(); at += width) {
        std::string line;
        for (std::size_t value = 0; value < width; ++value) line += std::format(" {:.5f}", made.rows[at + value]);
        spdlog::info("track: frame{}", line);
    }
    spdlog::info("track: end {}", made.rows.size() / width);
    recording.reset();
    recordOn.store(false, std::memory_order_relaxed);
}

void AfterPass(RE::BSFlattenedBoneTree& tree, RE::NiUpdateData& data, std::uint32_t flags)
{
    if (rigCount.load(std::memory_order_relaxed)) {
        std::shared_lock guard(lock);
        if (const auto found = rigs.find(&tree); found != rigs.end()) Apply(tree, found->second, data, flags);
    }
    if (recordOn.load(std::memory_order_relaxed)) Sample(tree);
}

std::int32_t Find(const RE::BSFlattenedBoneTree& tree, const RE::BSFixedString& name)
{
    const auto found = tree.boneMap.find(name);
    return found == tree.boneMap.end() ? -1 : found->second;
}

// Empty rig (no `twin`) when the skeleton lacks what the mirror needs.
Rig Build(const RE::BSFlattenedBoneTree& tree, bool firstPerson)
{
    Rig rig;
    rig.firstPerson = firstPerson;
    rig.anchor = Find(tree, firstPerson ? "Camera" : "Chest");
    rig.rightRoot = Find(tree, "RArm_Collarbone");
    rig.rightShoulder = Find(tree, "RArm_UpperArm");
    rig.rightElbow = Find(tree, "RArm_ForeArm1");
    rig.rightHand = Find(tree, "RArm_Hand");
    rig.weaponRight = Find(tree, "Weapon");
    rig.leftRoot = Find(tree, "LArm_Collarbone");
    rig.leftShoulder = Find(tree, "LArm_UpperArm");
    rig.weaponLeft = Find(tree, "WeaponLeft");
    const auto leftElbow = rig.leftElbow = Find(tree, "LArm_ForeArm1"), leftHand = rig.leftHand = Find(tree, "LArm_Hand");
    for (const auto index : { rig.anchor, rig.rightRoot, rig.rightShoulder, rig.rightElbow, rig.rightHand, rig.weaponRight, rig.leftRoot,
             rig.leftShoulder, rig.weaponLeft, leftElbow, leftHand })
        if (index < 0) return rig;
    const auto count = static_cast<std::size_t>(tree.boneCount);
    std::vector<std::int32_t> twin(count, -1);
    std::vector<Part> part(count, kNone);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& bone = tree.bone[index];
        const auto self = static_cast<std::int32_t>(index);
        // Parents come first in the array; a tree that breaks that is left alone.
        if (bone.parent >= self) return rig;
        if (self == rig.rightRoot) part[index] = kRightArm;
        else if (self == rig.rightShoulder) part[index] = kRightUpper;
        else if (self == rig.rightElbow) part[index] = kRightFore;
        else if (self == rig.rightHand) part[index] = kRightHand;
        else if (self == rig.leftRoot) part[index] = kCollar;
        else if (self == rig.leftShoulder) part[index] = kUpper;
        else if (self == leftElbow) part[index] = kFore;
        else if (self == leftHand) part[index] = kHand;
        else if (bone.parent >= 0) part[index] = part[bone.parent];
        const auto name = LeftTwin(bone.name.c_str());
        if (name.empty()) continue;
        if (const auto other = Find(tree, RE::BSFixedString(name.c_str())); other >= 0) twin[other] = self;
    }
    // The left gun must ride the hand, or the fitted arm would leave it behind.
    if (part[rig.weaponLeft] != kHand) return rig;
    const auto& shotBones = kShots[firstPerson].bones;
    const auto shotColumn = [&](std::string_view name) {
        const auto found = std::ranges::find(shotBones, name);
        return found == shotBones.end() ? -1 : static_cast<std::int32_t>(found - shotBones.begin());
    };
    rig.shotColumn.assign(count, -1);
    for (std::size_t index = 0; index < count; ++index) {
        if (static_cast<std::int32_t>(index) == rig.weaponLeft) rig.shotColumn[index] = shotColumn("Weapon");
        else if (twin[index] >= 0) rig.shotColumn[index] = shotColumn(tree.bone[twin[index]].name.c_str());
    }
    rig.twin = std::move(twin);
    rig.part = std::move(part);
    if (!firstPerson) {
        const auto spine = Find(tree, "SPINE1");
        rig.pelvis = Find(tree, "Pelvis");
        std::vector<bool> torso(count);
        for (std::size_t index = 0; index < count; ++index) {
            const auto parent = tree.bone[index].parent;
            torso[index] = static_cast<std::int32_t>(index) == spine || (parent >= 0 && torso[parent]);
        }
        std::vector<float> turn(count, -1.0F);
        bool whole = rig.pelvis >= 0;
        for (const auto& [name, share] : { std::pair{ "SPINE1", 1 / 3.0F }, std::pair{ "SPINE2", 2 / 3.0F }, std::pair{ "Chest", 1.0F }, std::pair{ "Neck", 0.5F }, std::pair{ "Head", 0.0F } }) {
            const auto index = Find(tree, name);
            whole = whole && index >= 0 && torso[index];
            if (index >= 0) turn[index] = share;
        }
        if (whole) rig.torso = std::move(torso), rig.spineTurn = std::move(turn);
    }
    return rig;
}

// The rig's left arm takes the grip's bones; a grip that lacks the arm's joints or the weapon bone leaves it mirrored.
void Fit(Rig& rig, const RE::BSFlattenedBoneTree& tree, std::span<const GripBone> grip, std::span<const GripBone> ready, const CastArm* casts)
{
    std::vector<Transform> place(rig.twin.size());
    std::vector<bool> has(rig.twin.size());
    for (const auto& bone : grip) {
        const auto index = Find(tree, RE::BSFixedString(bone.name.data()));
        if (index < 0) continue;
        place[index] = bone.place;
        has[index] = true;
    }
    for (const auto index : { rig.leftShoulder, rig.leftElbow, rig.leftHand, rig.weaponLeft })
        if (!has[index]) return;
    if (!ready.empty()) {
        // A bone the raised stance lacks keeps its relaxed place.
        rig.ready = place;
        for (const auto& bone : ready)
            if (const auto index = Find(tree, RE::BSFixedString(bone.name.data())); index >= 0 && has[index]) rig.ready[index] = bone.place;
    }
    if (casts && !casts->bones.empty()) {
        // A bone the clips lack keeps its grip.
        rig.column.assign(place.size(), -1);
        for (std::size_t column = 0; column < casts->bones.size(); ++column)
            if (const auto index = Find(tree, RE::BSFixedString(casts->bones[column].data())); index >= 0 && has[index])
                rig.column[index] = static_cast<std::int32_t>(column);
        rig.casts = casts;
        rig.shown = rig.from = place;
    }
    rig.grip = std::move(place);
    rig.gripped = std::move(has);
}

const RE::BSFlattenedBoneTree* Tree(RE::Actor& actor, bool firstPerson)
{
    const auto& biped = actor.GetBiped(firstPerson);
    auto* root = biped ? biped->GetRoot() : nullptr;
    return root ? RE::BSUtilities::GetFlattenedBoneTree(root) : nullptr;
}

bool Player(const RE::Actor& actor)
{
    return &actor == RE::PlayerCharacter::GetSingleton();
}

void Forget(const RE::BSFlattenedBoneTree* tree)
{
    if (!tree) return;
    std::unique_lock guard(lock);
    rigs.erase(tree);
    rigCount.store(static_cast<std::uint32_t>(rigs.size()), std::memory_order_relaxed);
}

std::shared_ptr<Command> CommandOf(RE::Actor& actor)
{
    std::scoped_lock guard(entriesLock);
    const auto found = entries.find(actor.GetFormID());
    return found == entries.end() ? nullptr : found->second.command;
}

}  // namespace

bool Install()
{
    // After B21_Vehicles' rider pose (100): the arms are posed over the seated body.
    fusionframework::bonetree::AfterPass(200, &AfterPass);
    if (auto* forms = RE::TESDataHandler::GetSingleton())
        for (const auto& keyword : kShotKeywords) shotKeywords.push_back(forms->LookupForm<RE::BGSKeyword>(keyword.id, keyword.plugin));
    return true;
}

void Configure(const Tuning& value)
{
    std::scoped_lock guard(tuningLock);
    tuning = value;
}

void Drop(std::uint32_t formID)
{
    std::scoped_lock guard(entriesLock);
    if (const auto found = entries.find(formID); found != entries.end()) {
        for (const auto* tree : found->second.trees) Forget(tree);
        entries.erase(found);
    }
}

// Another mod shows the player's body below the first-person hands. It makes the body's arms tiny, and the pose gave the
// left one its size back: its gun hung below the view as a third weapon. The body keeps the pose it has then.
bool BodyBelowHands(const RE::Actor& actor)
{
    const auto* camera = Player(actor) ? RE::PlayerCamera::GetSingleton() : nullptr;
    if (!camera || !camera->QCameraEquals(RE::CameraState::kFirstPerson)) return false;
    const auto *hands = actor.Get3D(true), *body = actor.Get3D(false);
    return hands && !hands->GetAppCulled() && body && !body->GetAppCulled();
}

void Set(RE::Actor& actor, bool on, const Grips* grips, const Casts* casts)
{
    const auto id = actor.GetFormID();
    if (!on) return Drop(id);
    std::scoped_lock guard(entriesLock);
    auto& entry = entries[id];
    entry.command->bodyBelowHands.store(BodyBelowHands(actor), std::memory_order_relaxed);
    const bool regrip = std::exchange(entry.grips, grips) != grips;
    for (const bool firstPerson : { false, true }) {
        const auto* tree = firstPerson && !Player(actor) ? nullptr : Tree(actor, firstPerson);
        auto& known = entry.trees[firstPerson];
        if (tree == known && !regrip) continue;
        Forget(known);
        known = tree;
        if (!tree) continue;
        auto rig = Build(*tree, firstPerson);
        rig.actor = id;
        if (rig.twin.empty()) {
            spdlog::warn("pose: {:08X} {} skeleton lacks an arm, weapon or anchor bone; not mirrored", id, firstPerson ? "1st-person" : "3rd-person");
            continue;
        }
        if (grips)
            Fit(rig, *tree, firstPerson ? grips->first : grips->third, firstPerson ? std::span<const GripBone>{} : grips->ready,
                !casts ? nullptr : firstPerson ? &casts->first : &casts->third);
        rig.command = entry.command;
        // A rebuilt rig does not replay the last shot.
        rig.kicksSeen = entry.command->kicks.load(std::memory_order_relaxed);
        std::unique_lock rigGuard(lock);
        rigs.insert_or_assign(tree, std::move(rig));
        rigCount.store(static_cast<std::uint32_t>(rigs.size()), std::memory_order_relaxed);
    }
}

void Lower(RE::Actor& actor, bool lowered, bool leftOnly, bool rightOnly, bool leftReloads)
{
    if (const auto command = CommandOf(actor)) {
        command->lowered.store(lowered, std::memory_order_relaxed);
        command->rightOnly.store(rightOnly, std::memory_order_relaxed);
        command->leftReloads.store(leftReloads, std::memory_order_relaxed);
        if (lowered) command->leftOnly.store(leftOnly, std::memory_order_relaxed);
    }
}

void Ready(RE::Actor& actor, bool raised)
{
    if (const auto command = CommandOf(actor)) command->ready.store(raised, std::memory_order_relaxed);
}

void Hips(RE::Actor& actor, std::uint32_t right, std::uint32_t left, bool striking)
{
    const auto command = CommandOf(actor);
    if (!command) return;
    command->heavy[0].store(right, std::memory_order_relaxed);
    command->heavy[1].store(left, std::memory_order_relaxed);
    command->striking.store(striking, std::memory_order_relaxed);
}

void Reach(RE::Actor& actor, float right, float left)
{
    const auto command = CommandOf(actor);
    if (!command) return;
    command->reach[0].store(std::max(right, kBarrelReach), std::memory_order_relaxed);
    command->reach[1].store(std::max(left, kBarrelReach), std::memory_order_relaxed);
}

void FreeLeftArm(RE::Actor& actor, bool free)
{
    if (const auto command = CommandOf(actor)) command->freeArm.store(free, std::memory_order_relaxed);
}

void Kick(RE::Actor& actor, const RE::BGSObjectInstance& weapon, std::string_view kind)
{
    const auto command = CommandOf(actor);
    if (!command) return;
    const auto* form = weapon.object ? static_cast<const RE::BGSKeywordForm*>(weapon.object->As<RE::TESObjectWEAP>()) : nullptr;
    const auto has = [&](std::uint16_t key) {
        auto* keyword = key < shotKeywords.size() ? shotKeywords[key] : nullptr;
        return form && keyword && form->HasKeyword(keyword, weapon.instanceData.get());
    };
    std::int32_t clips[2]{};
    for (const bool firstPerson : { false, true }) {
        const auto& view = kShots[firstPerson];
        auto clip = PickShot(view.rules, has);
        if (const auto found = std::ranges::find(view.fallback, kind, &ShotFallback::kind); clip < 0 && found != view.fallback.end()) clip = found->clip;
        (firstPerson ? command->shotFirst : command->shotThird).store(clip, std::memory_order_relaxed);
        clips[firstPerson] = clip;
    }
    // Kick runs on the game thread only.
    static std::int32_t logged[2]{ -2, -2 };
    if (Player(actor) && (clips[0] != logged[0] || clips[1] != logged[1])) {
        const auto folder = [](bool firstPerson, std::int32_t clip) { return clip < 0 ? std::string_view("none") : kShots[firstPerson].clips[clip].folder; };
        spdlog::info("pose: left shots play the fire clip of {} (1st person), {} (3rd person)", folder(true, clips[1]), folder(false, clips[0]));
        std::copy_n(clips, 2, logged);
    }
    command->kicks.fetch_add(1, std::memory_order_relaxed);
}

void Steady(RE::Actor& actor)
{
    if (const auto command = CommandOf(actor)) command->steadies.fetch_add(1, std::memory_order_relaxed);
}

void Slash(RE::Actor& actor)
{
    if (const auto command = CommandOf(actor)) command->slashes.fetch_add(1, std::memory_order_relaxed);
}

void Cast(RE::Actor& actor, Casting casting)
{
    if (const auto command = CommandOf(actor)) command->casting.store(casting, std::memory_order_relaxed);
}

void Record(RE::Actor& actor, std::string_view label, float seconds)
{
    const auto* camera = RE::PlayerCamera::GetSingleton();
    const bool firstPerson = Player(actor) && camera && camera->QCameraEquals(RE::CameraState::kFirstPerson);
    const auto* tree = Tree(actor, firstPerson);
    if (!tree) return;
    auto next = std::make_unique<Recording>();
    next->rig = Build(*tree, firstPerson);
    if (next->rig.twin.empty()) return;
    next->tree = tree;
    next->label = label;
    next->seconds = seconds;
    for (std::size_t index = 0; index < next->rig.part.size(); ++index)
        if (next->rig.part[index] >= kCollar) next->bones.push_back(static_cast<std::int32_t>(index));
    std::scoped_lock guard(recordLock);
    recording = std::move(next);
    recordOn.store(true, std::memory_order_relaxed);
}

void Mark(std::int32_t value)
{
    recordMark.store(value, std::memory_order_relaxed);
}

std::size_t Capture(RE::Actor& actor, std::string_view label, bool fromLeft, bool ready)
{
    const auto* camera = RE::PlayerCamera::GetSingleton();
    const bool firstPerson = Player(actor) && camera && camera->QCameraEquals(RE::CameraState::kFirstPerson);
    const auto* tree = Tree(actor, firstPerson);
    if (!tree) return 0;
    const auto rig = Build(*tree, firstPerson);
    if (rig.twin.empty()) return 0;
    Tuning tune;
    {
        std::scoped_lock guard(tuningLock);
        tune = tuning;
    }
    const auto plane = MirrorPlane(*tree, rig, tune, 0, 0);
    const auto frame = Frame(*tree, rig);
    std::size_t rows = 0;
    spdlog::info("grip: begin {} {}", label, firstPerson ? "first" : ready ? "ready" : "third");
    for (std::size_t index = 0; index < rig.part.size(); ++index) {
        if (rig.part[index] < kCollar) continue;
        const auto self = static_cast<std::int32_t>(index);
        Transform world;
        if (fromLeft) world = World(*tree, self);
        else if (self == rig.weaponLeft) world = Reflect(World(*tree, rig.weaponRight), plane, label.starts_with("melee") ? kMeleeFlip : kWeaponFlip);
        else if (rig.twin[index] >= 0) world = Reflect(World(*tree, rig.twin[index]), plane);
        else continue;
        const auto place = Relative(frame, world);
        const auto& r = place.rotate;
        spdlog::info("grip: bone {} {:.5f} {:.5f} {:.5f} {:.5f} {:.5f} {:.5f} {:.5f} {:.5f} {:.5f} {:.4f} {:.4f} {:.4f} {:.4f}", tree->bone[index].name.c_str(),
            r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2], r[2][0], r[2][1], r[2][2], place.translate[0], place.translate[1],
            place.translate[2], place.scale);
        ++rows;
    }
    spdlog::info("grip: end {}", rows);
    return rows;
}

std::string Describe(RE::Actor& actor)
{
    std::string out;
    for (const bool firstPerson : { false, true }) {
        if (firstPerson && !Player(actor)) continue;
        const auto* tree = Tree(actor, firstPerson);
        if (!tree) {
            out += std::format("[{} no bone tree] ", firstPerson ? "1st" : "3rd");
            continue;
        }
        const auto rig = Build(*tree, firstPerson);
        const char* posed = "not mirrored";
        float follow = 0;
        std::string hips;
        {
            std::shared_lock guard(lock);
            if (const auto found = rigs.find(tree); found != rigs.end()) {
                posed = found->second.grip.empty() ? "mirrored" : "own grip";
                follow = found->second.follow;
                const auto& known = found->second;
                hips = std::format(", chest turned back {:.0f} degrees, hip guns {}/{} held {:.2f}/{:.2f}", known.turnedBack / kRadians,
                    known.hip[0].seen >= kHipSeconds, known.hip[1].seen >= kHipSeconds, known.hip[0].held, known.hip[1].held);
            }
        }
        out += std::format("[{} tree {} bones, {}, inserted moves taken {:.2f}{}", firstPerson ? "1st" : "3rd", tree->boneCount, posed, follow, hips);
        if (rig.twin.empty()) {
            out += ", no rig] ";
            continue;
        }
        // The right gun's bone axes in world space, for the barrel-axis calibration.
        const auto weapon = World(*tree, rig.weaponRight);
        out += std::format(", Weapon axes X({:.2f} {:.2f} {:.2f}) Y({:.2f} {:.2f} {:.2f}) Z({:.2f} {:.2f} {:.2f}), heading {:.2f}", weapon.rotate[0][0],
            weapon.rotate[0][1], weapon.rotate[0][2], weapon.rotate[1][0], weapon.rotate[1][1], weapon.rotate[1][2], weapon.rotate[2][0],
            weapon.rotate[2][1], weapon.rotate[2][2], actor.data.angle.z);
        // In the view's frame: the shadow's right hand and Weapon bone beside the real right hand and both Weapon bones.
        const auto frame = Frame(*tree, rig);
        const auto text = [](const float* v) { return std::format("({:.1f} {:.1f} {:.1f})", v[0], v[1], v[2]); };
        const auto at = [&](std::int32_t bone) { return text(Relative(frame, World(*tree, bone)).translate); };
        out += std::format(", real right hand {} Weapon {} left hand {} WeaponLeft {}", at(rig.rightHand), at(rig.weaponRight), at(rig.leftHand), at(rig.weaponLeft));
        if (shadow::Arm arm; shadow::Read(actor.GetFormID(), firstPerson, arm)) {
            const auto place = [&](std::string_view name) {
                const auto found = std::ranges::find(*arm.names, name);
                return found == arm.names->end() ? std::string("none") : text(arm.places[found - arm.names->begin()].translate);
            };
            out += std::format(", shadow right hand {} Weapon {}", place("RArm_Hand"), place("Weapon"));
        } else out += ", no shadow arm";
        out += "] ";
    }
    return out;
}
}  // namespace dw::pose
