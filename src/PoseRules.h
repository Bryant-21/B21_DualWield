#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Pure pose rules (no RE:: types), unit-tested in tests/tests.cpp.
namespace dw::pose {

// A NiTransform as FO4 stores it: rotate[r] is the parent-space image of local axis r, so a child's world is
// Compose(parent world, child local). Checked in game against the engine's own bone worlds (Pose.cpp ConventionError).
struct Transform {
    float rotate[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    float translate[3]{};
    float scale{ 1 };
};

struct Plane {
    float point[3]{};
    float normal[3]{ 1, 0, 0 };  // unit length
};

constexpr Transform Compose(const Transform& parent, const Transform& local)
{
    Transform out;
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 3; ++c)
            out.rotate[r][c] = local.rotate[r][0] * parent.rotate[0][c] + local.rotate[r][1] * parent.rotate[1][c] +
                local.rotate[r][2] * parent.rotate[2][c];
    for (std::size_t c = 0; c < 3; ++c)
        out.translate[c] = parent.translate[c] + parent.scale * (local.translate[0] * parent.rotate[0][c] +
            local.translate[1] * parent.rotate[1][c] + local.translate[2] * parent.rotate[2][c]);
    out.scale = parent.scale * local.scale;
    return out;
}

// The local transform that Compose(parent, local) turns back into `world`.
constexpr Transform Relative(const Transform& parent, const Transform& world)
{
    Transform out;
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 3; ++c)
            out.rotate[r][c] = world.rotate[r][0] * parent.rotate[c][0] + world.rotate[r][1] * parent.rotate[c][1] +
                world.rotate[r][2] * parent.rotate[c][2];
    const float scale = parent.scale != 0 ? parent.scale : 1;
    for (std::size_t c = 0; c < 3; ++c)
        out.translate[c] = ((world.translate[0] - parent.translate[0]) * parent.rotate[c][0] +
            (world.translate[1] - parent.translate[1]) * parent.rotate[c][1] +
            (world.translate[2] - parent.translate[2]) * parent.rotate[c][2]) / scale;
    out.scale = world.scale / scale;
    return out;
}

// Arm bones: FO4's human skeletons (vanilla 3rd- and 1st-person skeleton.nif rest poses) build every LArm_*
// bone as its RArm_* twin reflected with the local Z axis turned back, so that is the flip that makes a reflected
// right-arm bone a valid left-arm bone.
inline constexpr std::uint32_t kArmFlip = 0b100;

// `world` reflected through `plane`. A reflection alone is not a rotation, so the images of the local axes in `flip`
// (bit 0 = X, 1 = Y, 2 = Z; one or three of them) are turned back.
// Between two places of one bone: translation and scale straight, the axes blended and squared up again. Good for
// two stances of an arm, not for places half a turn apart.
inline Transform Blend(const Transform& a, const Transform& b, float amount)
{
    Transform out;
    out.scale = a.scale + (b.scale - a.scale) * amount;
    for (int i = 0; i < 3; ++i) {
        out.translate[i] = a.translate[i] + (b.translate[i] - a.translate[i]) * amount;
        for (int j = 0; j < 3; ++j) out.rotate[i][j] = a.rotate[i][j] + (b.rotate[i][j] - a.rotate[i][j]) * amount;
    }
    auto& r = out.rotate;
    const auto dot = [](const float u[3], const float v[3]) { return u[0] * v[0] + u[1] * v[1] + u[2] * v[2]; };
    const auto unit = [&](float v[3]) {
        const float length = std::sqrt(dot(v, v));
        for (int i = 0; i < 3 && length > 0; ++i) v[i] /= length;
    };
    unit(r[0]);
    const float along = dot(r[1], r[0]);
    for (int i = 0; i < 3; ++i) r[1][i] -= along * r[0][i];
    unit(r[1]);
    const float cross[3]{ r[0][1] * r[1][2] - r[0][2] * r[1][1], r[0][2] * r[1][0] - r[0][0] * r[1][2], r[0][0] * r[1][1] - r[0][1] * r[1][0] };
    // A mirrored bone keeps its handedness.
    const float side = dot(cross, a.rotate[2]) < 0 ? -1.0F : 1.0F;
    for (int i = 0; i < 3; ++i) r[2][i] = side * cross[i];
    return out;
}

constexpr Transform Reflect(const Transform& world, const Plane& plane, std::uint32_t flip = kArmFlip)
{
    Transform out = world;
    for (std::size_t r = 0; r < 3; ++r) {
        const float along = world.rotate[r][0] * plane.normal[0] + world.rotate[r][1] * plane.normal[1] + world.rotate[r][2] * plane.normal[2];
        const float sign = (flip >> r) & 1U ? -1.0F : 1.0F;
        for (std::size_t c = 0; c < 3; ++c) out.rotate[r][c] = sign * (world.rotate[r][c] - 2 * along * plane.normal[c]);
    }
    const float distance = (world.translate[0] - plane.point[0]) * plane.normal[0] + (world.translate[1] - plane.point[1]) * plane.normal[1] +
        (world.translate[2] - plane.point[2]) * plane.normal[2];
    for (std::size_t c = 0; c < 3; ++c) out.translate[c] = world.translate[c] - 2 * distance * plane.normal[c];
    return out;
}

// A rigid move of an arm in world space: a turn of `angle` radians about the unit `axis` through `pivot`, then `shift`.
struct Swing {
    float pivot[3]{};
    float axis[3]{ 1, 0, 0 };
    float angle{};
    float shift[3]{};
};

inline void Turn(float vector[3], const float axis[3], float angle)
{
    // Rodrigues' rotation.
    const float c = std::cos(angle), s = std::sin(angle);
    const float along = axis[0] * vector[0] + axis[1] * vector[1] + axis[2] * vector[2];
    const float cross[3]{ axis[1] * vector[2] - axis[2] * vector[1], axis[2] * vector[0] - axis[0] * vector[2],
        axis[0] * vector[1] - axis[1] * vector[0] };
    for (std::size_t i = 0; i < 3; ++i) vector[i] = vector[i] * c + cross[i] * s + axis[i] * along * (1 - c);
}

inline Transform Moved(const Transform& world, const Swing& swing)
{
    Transform out = world;
    float offset[3]{ world.translate[0] - swing.pivot[0], world.translate[1] - swing.pivot[1], world.translate[2] - swing.pivot[2] };
    if (swing.angle != 0) {
        for (auto& row : out.rotate) Turn(row, swing.axis, swing.angle);
        Turn(offset, swing.axis, swing.angle);
    }
    for (std::size_t i = 0; i < 3; ++i) out.translate[i] = swing.pivot[i] + offset[i] + swing.shift[i];
    return out;
}

inline float Dot(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline float Length(const float vector[3])
{
    return std::sqrt(Dot(vector, vector));
}

// Sets the swing's turn to the shortest one that takes direction `from` to direction `to` (any lengths). Parallel
// directions get no turn.
inline void TurnTo(Swing& swing, const float from[3], const float to[3])
{
    const float axis[3]{ from[1] * to[2] - from[2] * to[1], from[2] * to[0] - from[0] * to[2], from[0] * to[1] - from[1] * to[0] };
    const float sine = Length(axis);
    swing.angle = 0;
    if (sine < 1e-6F) return;
    for (std::size_t i = 0; i < 3; ++i) swing.axis[i] = axis[i] / sine;
    swing.angle = std::atan2(sine, Dot(from, to));
}

// An arm of another torso put on this one: from its shoulder `from` to `to`, turned about up as far as the line from each
// torso's shoulder to its other one differs.
inline Swing OntoTorso(const float from[3], const float fromOther[3], const float to[3], const float toOther[3])
{
    Swing swing;
    const float theirs[3]{ fromOther[0] - from[0], fromOther[1] - from[1], 0 }, ours[3]{ toOther[0] - to[0], toOther[1] - to[1], 0 };
    TurnTo(swing, theirs, ours);
    for (std::size_t i = 0; i < 3; ++i) swing.pivot[i] = from[i], swing.shift[i] = to[i] - from[i];
    return swing;
}

// How a torso stands: the chest's own up, and its turn to the right of the body's facing in radians. From the roots of
// the two collarbones, which sit side by side above the chest bone. `right` is the body's own right.
struct Torso {
    float up[3]{ 0, 0, 1 };
    float turn{};
};
inline Torso TorsoOf(const float chest[3], const float leftCollar[3], const float rightCollar[3], const float right[3])
{
    Torso out;
    float side[3], ahead[3];
    for (std::size_t i = 0; i < 3; ++i) {
        out.up[i] = (leftCollar[i] + rightCollar[i]) / 2 - chest[i];
        side[i] = rightCollar[i] - leftCollar[i];
    }
    const float size = Length(out.up);
    for (auto& value : out.up) value /= std::max(size, 1e-4F);
    for (std::size_t i = 0; i < 3; ++i) ahead[i] = out.up[(i + 1) % 3] * side[(i + 2) % 3] - out.up[(i + 2) % 3] * side[(i + 1) % 3];
    out.turn = std::atan2(Dot(right, ahead), Dot(right, side));
    return out;
}

// A gun held in both hands at the hip turns the chest far to the right, over the hips or with them. Two guns need it to
// face ahead: how far to turn it back. A waist wrings some 40 degrees, so hips turned further keep the rest.
inline float TurnBack(float chest, float hips)
{
    constexpr float waist = 0.7F;
    return std::max(0.0F, chest - std::max(0.0F, hips - waist));
}

// How much of the `angle` a torso is turned back its bend takes along. A crouch bends the way the chest faces, a look down
// straight ahead already: the bend turns as far as ahead (one backward, as far as behind). One to the side has no nearer
// end and keeps its place, eased.
inline float BendTurn(const float up[3], const float right[3], const float forward[3], float angle)
{
    const float ahead = Dot(up, forward);
    const float off = std::atan2(ahead < 0 ? -Dot(up, right) : Dot(up, right), std::abs(ahead));
    return std::clamp(std::min(off, 2 * (1.5708F - off)), 0.0F, angle);
}

// Seen from above the barrel points where the body faces, give or take 45 degrees. A sprint or a relaxed run in power
// armor carries the gun across the chest. A barrel that points up or down has no such direction and counts as ahead.
inline bool PointsAhead(const float barrel[3], const float forward[3])
{
    const float level = std::hypot(barrel[0], barrel[1]);
    return level < 0.2F || (barrel[0] * forward[0] + barrel[1] * forward[1]) / level > 0.7F;
}

// Two-bone reach: an arm of lengths `upper` and `fore` rooted at `shoulder` bends toward `hint` and puts its hand at
// `target`, or as near as it reaches. Writes the elbow and the hand it gets.
inline void Reach(const float shoulder[3], const float target[3], const float hint[3], float upper, float fore, float elbow[3], float hand[3])
{
    float line[3]{ target[0] - shoulder[0], target[1] - shoulder[1], target[2] - shoulder[2] };
    const float distance = std::max(Length(line), 1e-4F);
    for (auto& value : line) value /= distance;
    const float reach = std::clamp(distance, std::abs(upper - fore) + 0.01F, upper + fore - 0.01F);
    const float along = (upper * upper - fore * fore + reach * reach) / (2 * reach);
    const float out = std::sqrt(std::max(0.0F, upper * upper - along * along));
    // The bend direction: the hint's part across the shoulder-to-target line.
    float bend[3]{ hint[0] - shoulder[0], hint[1] - shoulder[1], hint[2] - shoulder[2] };
    const float onLine = Dot(bend, line);
    for (std::size_t i = 0; i < 3; ++i) bend[i] -= onLine * line[i];
    const float size = Length(bend);
    for (std::size_t i = 0; i < 3; ++i) {
        elbow[i] = shoulder[i] + along * line[i] + (size > 1e-4F ? out * bend[i] / size : 0.0F);
        hand[i] = shoulder[i] + reach * line[i];
    }
}

// An arm let down from wherever the animation holds it. At `amount` 1 the hand hangs `direction` (unit) from the
// shoulder, the arm all but straight; in between the hand goes there in a straight line. Every arm bone first turns
// about the shoulder by `carry`; then the upper arm by `upper` and the forearm, with the hand on it, by `fore`. Those
// two only open or close the elbow in the plane the arm is already bent in, so no bone rolls against its neighbour
// (a forearm that does collapses its sleeve).
inline void LetDown(const float shoulder[3], const float elbow[3], const float hand[3], const float direction[3], float amount, Swing& carry,
    Swing& upper, Swing& fore)
{
    float upperBone[3], foreBone[3], line[3], want[3], target[3], carried[3], bent[3], reached[3], upperNow[3], foreNow[3];
    for (std::size_t i = 0; i < 3; ++i) upperBone[i] = elbow[i] - shoulder[i], foreBone[i] = hand[i] - elbow[i], line[i] = hand[i] - shoulder[i];
    const float upperLength = Length(upperBone), foreLength = Length(foreBone);
    for (std::size_t i = 0; i < 3; ++i) {
        target[i] = hand[i] + (shoulder[i] + direction[i] * (upperLength + foreLength) * 0.95F - hand[i]) * amount;
        want[i] = target[i] - shoulder[i];
    }
    TurnTo(carry, line, want);
    if (carry.angle != 0) {
        Turn(upperBone, carry.axis, carry.angle);
        Turn(foreBone, carry.axis, carry.angle);
    }
    for (std::size_t i = 0; i < 3; ++i) carried[i] = shoulder[i] + upperBone[i];
    Reach(shoulder, target, carried, upperLength, foreLength, bent, reached);
    for (std::size_t i = 0; i < 3; ++i) upperNow[i] = bent[i] - shoulder[i], foreNow[i] = reached[i] - bent[i];
    TurnTo(upper, upperBone, upperNow);
    TurnTo(fore, foreBone, foreNow);
    for (std::size_t i = 0; i < 3; ++i) {
        carry.pivot[i] = upper.pivot[i] = shoulder[i];
        fore.pivot[i] = carried[i];
        fore.shift[i] = bent[i] - carried[i];
    }
}

// A bone's move (a local transform put on top of its place) as its mirror image's move: Reflect(Compose(place, move),
// plane, flip) is Compose(Reflect(place, plane, flip), MirrorMove(move, flip)) whatever the plane.
constexpr Transform MirrorMove(const Transform& move, std::uint32_t flip)
{
    const auto sign = [&](std::size_t axis) { return (flip >> axis) & 1U ? -1.0F : 1.0F; };
    Transform out = move;
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) out.rotate[r][c] = sign(r) * sign(c) * move.rotate[r][c];
        out.translate[r] = sign(r) * move.translate[r];
    }
    return out;
}

// A bone at `world` under a parent that went from `before` to `after`, with `move` put between them: what a node another
// mod puts between two bones (Tacticool's carriers) does to the child in a node pass. A right-arm bone's such move,
// mirrored (MirrorMove with the parent's flip), gives the left arm the reflection of the right one as drawn.
constexpr Transform Carried(const Transform& before, const Transform& after, const Transform& move, const Transform& world)
{
    return Compose(Compose(after, move), Relative(before, world));
}

// Two guns apart: the turn (radians, at most 0.6) about the vertical through the right shoulder, forward to the right
// seen from above, that takes the right gun `gap` clear of the mirror plane on its own side, at its grip and `reach`
// along its barrel. 0 when it already is.
inline float TurnOut(const float grip[3], const float barrel[3], const float shoulder[3], const Plane& plane, float reach, float gap)
{
    float turn = 0;
    for (const float along : { 0.0F, reach }) {
        float point[3], fromPlane[3];
        for (std::size_t c = 0; c < 3; ++c) point[c] = grip[c] + barrel[c] * along, fromPlane[c] = point[c] - plane.point[c];
        const float distance = Dot(fromPlane, plane.normal);
        const float arm = std::hypot(point[0] - shoulder[0], point[1] - shoulder[1]);
        if (distance < gap && arm > 1) turn = std::max(turn, (gap - distance) / arm);
    }
    return std::min(turn, 0.6F);
}

// A hand's walk and run sway: how far it is from `rest`, which follows it `follow` (0..1) of the way each frame. A
// stance change, a swing or a shot moves the hand much further than a stride bobs it; `rest` is dragged along so the
// sway never passes `reach` (a left baton beside a right pistol rose and sank with every raise of the pistol and went
// into the body). `weight` (0..1) is how much of it shows: none while the right gun reloads or just
// fired. Until it shows again `rest` stays where the hand left it; following the reload's drop turned the hand's way
// back up into sway, and the left baton rose to the top of the screen after each right reload.
inline void Sway(float rest[3], const float now[3], float follow, float reach, float weight, float sway[3])
{
    if (weight <= 0) {
        std::fill_n(sway, 3, 0.0F);
        return;
    }
    for (std::size_t i = 0; i < 3; ++i) {
        rest[i] += (now[i] - rest[i]) * follow * weight;
        sway[i] = now[i] - rest[i];
    }
    if (const float length = Length(sway); length > reach)
        for (std::size_t i = 0; i < 3; ++i) sway[i] *= reach / length, rest[i] = now[i] - sway[i];
    for (std::size_t i = 0; i < 3; ++i) sway[i] *= weight;
}

// The actor's right, level, from its heading (FO4: 0 faces +Y, turning clockwise seen from above).
inline void HeadingRight(float heading, float right[3])
{
    right[0] = std::cos(heading), right[1] = -std::sin(heading), right[2] = 0;
}

// First person, two of a kind, across the view in game units from the centre line: `rest` is where the right hand
// rests (Sway) as the animation has it, `sway` its stride from there. The sprint holds the pistol up in the middle of
// the view and swings it out and back with every stride (_1stperson pistol WPNSprint.hkx); its mirror image swung in
// to meet it each step. The right arm moves `out`, so the hand rests at least `gap` from the centre
// line, and the mirrored left arm is carried `carry` towards the right, so it strides the same way as the right one:
// the guns keep their spacing.
struct Apart {
    float out{}, carry{};
};
inline Apart KeepApart(float rest, float sway, float spread, float gap)
{
    return { std::max(spread, gap - rest), 2 * sway };
}

// One entry of the race's subgraph data (Shots.inc): the weapon keywords it asks for (indexes into kShotKeywords) and
// the fire clip its animation folders give.
struct ShotRule {
    std::uint16_t keys[6]{};
    std::uint8_t count{};
    std::uint16_t clip{};
};

// The fire clip of the folder the engine picks for a weapon: an entry whose every keyword the weapon has, the one with
// the most keywords winning, the first of equals. -1 when none fits.
template <class Has>
constexpr std::int32_t PickShot(std::span<const ShotRule> rules, Has&& has)
{
    std::int32_t best = -1;
    std::uint8_t most = 0;
    for (const auto& rule : rules) {
        if (best >= 0 && rule.count <= most) continue;
        if (std::all_of(rule.keys, rule.keys + rule.count, has)) best = rule.clip, most = rule.count;
    }
    return best;
}

// A melee swing over `length` seconds: the arm rises to -1 in the first 30%, strikes through to +1 by 55% (the hit is
// due as it passes 0, at `kSlashHit` of the length) and comes back to 0.
inline constexpr float kSlashHit = 0.425F;
// What a left-hand spell is doing: charging or held charged, let go (the throw), or running (a held spell).
enum class Casting : std::uint8_t { kNone, kCharge, kRelease, kStream };

// The left arm's cast clips, recorded from the real cast (Casts.inc). The wind-ups come twice: from the arm at rest
// (Low) and from the hand-up idle a cast leaves it in for some seconds (Up). kReady and kStream are what a charged and
// a running spell hold; kRelease and kStreamEnd run from the let-go all the way back to rest.
enum class Clip : std::uint8_t { kRest, kChargeLow, kChargeUp, kReady, kRelease, kStreamLow, kStreamUp, kStream, kStreamEnd, kCount };
inline constexpr float kClipRate{ 30 };

// How much a mirrored left arm keeps its place `seconds` after a right shot: whole while the shot's recoil plays, then
// easing back to the live mirror.
constexpr float SteadyShare(float seconds)
{
    constexpr float hold = 0.35F, ease = 0.15F;
    return seconds < 0 ? 0 : seconds < hold ? 1 : seconds < hold + ease ? 1 - (seconds - hold) / ease : 0;
}

// Which clip plays next. A change in what the spell is doing starts that cast's clip, the wind-up recorded from where
// the hand is (`up`: nearer the hand-up idle than its rest); a clip that is `over` hands on to the one after it.
constexpr Clip Follow(Clip now, bool over, Casting before, Casting casting, bool up)
{
    using enum Clip;
    if (casting != before) {
        switch (casting) {
        case Casting::kCharge: return up ? kChargeUp : kChargeLow;
        case Casting::kStream: return up ? kStreamUp : kStreamLow;
        case Casting::kRelease: return kRelease;
        default:
            if (now == kStreamLow || now == kStreamUp || now == kStream) return kStreamEnd;
            // Let go before it was charged: nothing is cast.
            if (now == kChargeLow || now == kChargeUp || now == kReady) return kRest;
            break;
        }
    }
    if (!over) return now;
    switch (now) {
    case kChargeLow:
    case kChargeUp: return kReady;
    case kStreamLow:
    case kStreamUp: return kStream;
    case kRelease:
    case kStreamEnd: return kRest;
    default: return now;
    }
}

// Where a clip of `frames` frames is `seconds` after it began: between `frame` and `next`, `share` of the way. After
// its last frame a clip goes round from frame `loop`; `loop` == `frames` plays once, holds its last frame and is `over`.
struct ClipAt {
    std::uint32_t frame{}, next{};
    float share{};
    bool over{};
};
constexpr ClipAt At(float seconds, std::uint32_t frames, std::uint32_t loop)
{
    if (!frames) return { 0, 0, 0, true };
    const float place = seconds > 0 ? seconds * kClipRate : 0;
    const bool once = loop >= frames;
    if (once && place >= static_cast<float>(frames - 1)) return { frames - 1, frames - 1, 0, true };
    auto frame = static_cast<std::uint32_t>(place);
    const float share = place - static_cast<float>(frame);
    if (frame >= frames) frame = loop + (frame - loop) % (frames - loop);
    return { frame, frame + 1 < frames ? frame + 1 : once ? frame : loop, share, false };
}

constexpr float SlashCurve(float sinceStart, float length)
{
    if (sinceStart < 0 || length <= 0 || sinceStart >= length) return 0;
    const float t = sinceStart / length;
    if (t < 0.3F) return -(t / 0.3F);
    if (t < 0.55F) return -1 + 2 * (t - 0.3F) / 0.25F;
    return 1 - (t - 0.55F) / 0.45F;
}

// The left twin of a right-arm bone name; empty when the bone has none.
inline std::string LeftTwin(std::string_view right)
{
    constexpr std::string_view prefix = "RArm_";
    if (right.size() <= prefix.size() || right.substr(0, prefix.size()) != prefix) return {};
    return "LArm_" + std::string(right.substr(prefix.size()));
}
}  // namespace dw::pose
