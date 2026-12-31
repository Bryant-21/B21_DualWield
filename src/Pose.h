#pragma once

#include "PoseRules.h"

#include <span>

// The dual-wield arm pose: each frame, once the skeleton's world transforms are final, the left arm's are replaced by
// the right arm's reflected. That takes the left hand off the right gun (animation or hand IK, whichever put it there)
// and holds the left gun the way the right hand holds the right one.
namespace dw::pose {
inline Transform From(const RE::NiTransform& transform)
{
    Transform out;
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) out.rotate[r][c] = transform.rotate.entry[r][c];
        out.translate[r] = transform.translate[r];
    }
    out.scale = transform.scale;
    return out;
}

// [Pose] in B21_DualWield.toml.
struct Tuning {
    // Seconds the guns take to go down or come back up.
    float lowerSeconds{ 0.25F };
    // First person: game units both guns drop below the view while lowered.
    float lowerDistance{ 45.0F };
    // Third person: degrees in front of straight down, and out to the side, the lowered arms hang.
    float lowerDegrees{ 20.0F };
    float lowerOutDegrees{ 15.0F };
    // Unused: a left shot plays its weapon's own fire clip. DualWield.cpp still reads them (TOML, Tune 3-5).
    float kickSeconds{ 0.18F };
    float kickDegrees{ 5.0F };
    float kickBack{ 1.5F };
    // First person: game units each gun sits further out from the centre.
    float spread{ 3.0F };
    // Least game units from the centre line to each gun: the body's in third person, the view's in first.
    float gap{ 8.0F };
    // Calibration, not in the TOML: the Weapon bone's local axis the barrel lies along (0 X, 1 Y, 2 Z).
    std::uint32_t barrelAxis{ 1 };
    // The left hand's melee swing: seconds, degrees the arm rises and then strikes through, game units it reaches forward.
    float swingSeconds{ 0.5F };
    float swingDegrees{ 45.0F };
    float swingReach{ 10.0F };
    // A left-hand spell's cast: seconds the arm takes to cross from one cast clip into the next.
    float castSeconds{ 0.1F };
    // Test aid, not in the TOML: both guns stay lowered, so the lowered pose can be looked at.
    bool hold{};
    // Test aid, not in the TOML: while the Pip-Boy is up, 0 frees the left arm and hides the left gun (what ships),
    // 1 frees the arm and shows the gun, 2 keeps the arm mirrored.
    std::uint32_t pipboy{};
    // Test aid, not in the TOML: off, heavy guns are held as before the chest turned ahead for them.
    bool hips{ true };
};

// A hand's own grip: the left arm's bones in the skeleton's frame (first person: the Camera bone; third person: the
// chest's place with the actor's facing), taken from the game's own pose for that kind of item (Grips.inc).
struct GripBone {
    std::string_view name;
    Transform place;
};
struct Grips {
    // `ready`: third person with the weapon up; empty = `third`, the relaxed stance, serves both.
    std::span<const GripBone> third, first, ready;
};

// A spell hand's cast, as the left arm played it under the real cast animation (Casts.inc): per clip (PoseRules.h Clip)
// every arm bone's place in the skeleton's frame, frame by frame at kClipRate. Third person: from the left shoulder,
// not the chest, with the actor's facing.
struct CastClip {
    std::uint32_t frames{};
    // The frame the clip goes back to after its last; `frames`: it plays once.
    std::uint32_t loop{};
    // frames x bones x 9: rotation rows 0 and 1, translation.
    const float* places{};
};
struct CastArm {
    std::span<const std::string_view> bones;
    // Per bone: 1, or -1 where the bone's axes are left-handed (row 2 = side x the cross product of rows 0 and 1).
    std::span<const float> sides;
    CastClip clips[static_cast<std::size_t>(Clip::kCount)];
};
struct Casts {
    CastArm third, first;
};

// Game data ready: hooks BSFlattenedBoneTree's downward passes. False when the hook failed (logged).
bool Install();
void Configure(const Tuning& tuning);
// Any thread. Poses (or stops posing) the left arm on the actor's skeletons: third person, and first person for the
// player. `grips`: the left hand's own grip (static storage); null, or a view it has no bones for, mirrors the right arm.
// `casts`: a spell hand's cast clips, played in step with Cast in place of the grip.
// Cheap to repeat every frame: a skeleton is only rebuilt when the actor's bone tree or the grip changed.
void Set(RE::Actor& actor, bool on, const Grips* grips = nullptr, const Casts* casts = nullptr);
// Set(actor, false) for an actor that may be gone.
void Drop(std::uint32_t formID);
// Both guns go down (reloading) or come back up; `leftOnly`: only the left gun goes down; `rightOnly`: only the right
// one, and a mirrored left arm holds still meanwhile; `leftReloads`: the left gun reloads, alone or beside the right one.
void Lower(RE::Actor& actor, bool lowered, bool leftOnly = false, bool rightOnly = false, bool leftReloads = false);
// Third person: the actor's weapon is up, not relaxed, so a hand with its own grip takes its raised stance.
void Ready(RE::Actor& actor, bool raised);
// Each hand's heavy gun (its form ID; 0: none, or another kind of weapon). One the game carries at the hip is held there
// in either hand: third person only. `striking`: a bash is on, which keeps its own arms.
void Hips(RE::Actor& actor, std::uint32_t right, std::uint32_t left, bool striking);
// Game units from each gun's grip to its muzzle: two guns are kept apart along that length.
void Reach(RE::Actor& actor, float right, float left);
// The Pip-Boy is coming up, up or going down, or the engine plays an item use idle (shadow::Activating): the left arm
// is that animation's, not the right arm's mirror, and the left weapon is out of sight.
void FreeLeftArm(RE::Actor& actor, bool free);
// The left gun fired: the left arm plays that weapon's own fire clip, the one the engine would pick from the race's
// subgraph data by its keywords, else the clip of its `kind` (grips::Name).
void Kick(RE::Actor& actor, const RE::BGSObjectInstance& weapon, std::string_view kind);
// The right gun fired: a mirrored left arm keeps its place instead of copying the recoil.
void Steady(RE::Actor& actor);
// The left hand's melee weapon swings.
void Slash(RE::Actor& actor);
// The left hand's spell: the arm, hand and fingers play the cast's clips (wind-up, hold, the way back to rest).
void Cast(RE::Actor& actor, Casting casting);
// Test aid: logs the arm of the view in use as Grips.inc rows ("grip: ..."), the right arm reflected or the left arm
// as it is; `ready` marks a third-person capture as the raised stance. Returns the rows written.
std::size_t Capture(RE::Actor& actor, std::string_view label, bool fromLeft, bool ready);
// Test aid: logs the left arm of the view in use frame by frame for `seconds` ("track: ..."), as it stands after this
// mod's pose, each frame with the number last given to Mark (the left caster's state): tools/casts_from_log.py.
void Record(RE::Actor& actor, std::string_view label, float seconds);
void Mark(std::int32_t value);
// Diagnostics: the actor's skeleton trees, arm bone pairs and weapon bones.
std::string Describe(RE::Actor& actor);
}
