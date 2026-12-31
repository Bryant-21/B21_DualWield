#include "pch.h"
#include "Grips.h"

namespace dw::grips {
namespace {
using pose::GripBone;
#include "Grips.inc"
#include "Casts.inc"
}  // namespace

const pose::Grips* Of(Kind kind)
{
    const auto& grips = kGrips[static_cast<std::size_t>(kind)];
    return grips.third.empty() && grips.first.empty() ? nullptr : &grips;
}

const pose::Casts* Casts()
{
    return kCasts.third.bones.empty() && kCasts.first.bones.empty() ? nullptr : &kCasts;
}
}  // namespace dw::grips
