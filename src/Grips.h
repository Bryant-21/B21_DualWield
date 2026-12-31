#pragma once

#include "Pose.h"

// What kind of item a hand holds, by how the game holds it, and each kind's own grip for the left hand: the game's
// right-hand pose for it, reflected (Grips.inc, written by tools/grips_from_log.py from `SaveGrip` captures).
namespace dw::grips {
enum class Kind : std::uint8_t { kNone, kPistol, kRifle, kShoulder, kHip, kMelee1H, kMelee2H, kUnarmed, kSpell };

inline constexpr std::string_view kNames[]{ "none", "pistol", "rifle", "shoulder", "hip", "melee1h", "melee2h", "unarmed", "spell" };

constexpr std::string_view Name(Kind kind)
{
    return kNames[static_cast<std::size_t>(kind)];
}

// Null for a kind that has no capture yet: that hand mirrors the right arm.
const pose::Grips* Of(Kind kind);
// A spell hand's cast clips (Casts.inc, written by tools/casts_from_log.py); null while none are recorded.
const pose::Casts* Casts();
}
