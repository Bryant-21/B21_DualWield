#include "pch.h"

#include "DualWieldRules.h"
#include "LeftClip.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <utility>

namespace dw::leftclip {
namespace {
using Value = Scaleform::GFx::Value;
using Advance = void (*)(RE::IMenu*, float, std::uint64_t);

constexpr const char* kField = "B21DualWieldLeftClip";
constexpr double kGap = 10;
// How long the counter stays after the left count changes, then how long it fades, as the game's own does.
constexpr float kHoldSeconds = 4, kFadeSeconds = 0.5F;
constexpr std::array kRightParts{ "ClipCount_tf", "ReserveCount_tf", "AmmoLineInstance" };
Advance originalAdvance{};
std::atomic<int> leftRounds{ -1 };
std::atomic<bool> rightGun{};

// The HUD's own thread only.
std::array<bool, kRightParts.size()> partShown{};
bool partsHidden{};
CounterFade fade;

double Number(const Value& object, const char* name, double fallback = 0)
{
    Value value;
    return object.GetMember(name, &value) && value.IsNumber() ? value.GetNumber() : fallback;
}

bool FieldOf(Scaleform::GFx::Movie& movie, Value& counter, const Value& clip, Value& field)
{
    if (counter.GetMember(kField, &field) && field.IsObject()) return true;
    Value format;
    movie.CreateObject(&field, "flash.text.TextField");
    if (!field.IsObject() || !clip.GetMember("defaultTextFormat", &format) || !counter.SetMember(kField, field)) return false;
    format.SetMember("align", Value("right"));
    field.SetMember("defaultTextFormat", format);
    field.SetMember("selectable", Value(false));
    field.SetMember("mouseEnabled", Value(false));
    counter.Invoke("addChild", nullptr, &field, 1);
    partsHidden = false;
    fade = {};
    return true;
}

// Beside a right-hand melee weapon the right gun's numbers are stale, so only the left gun's show.
void HideRightParts(Value& counter, bool hide)
{
    if (hide == partsHidden) return;
    partsHidden = hide;
    for (std::size_t i = 0; i < kRightParts.size(); ++i) {
        Value part, visible;
        if (!counter.GetMember(kRightParts[i], &part) || !part.IsObject()) continue;
        if (hide) partShown[i] = !part.GetMember("visible", &visible) || !visible.IsBoolean() || visible.GetBoolean();
        part.SetMember("visible", Value(!hide && partShown[i]));
    }
}

// In the game's own counter, whose color and place it takes: a field added to RightMeters_mc beside it was never drawn.
void Show(RE::IMenu& menu, int rounds, double own)
{
    Value right, counter, clip, field;
    if (!menu.uiMovie || !menu.menuObj.IsObject() || !menu.menuObj.GetMember("RightMeters_mc", &right) || !right.IsObject() ||
        !right.GetMember("AmmoCount_mc", &counter) || !counter.IsObject() || !counter.GetMember("ClipCount_tf", &clip) || !clip.IsObject())
        return;
    // Another HUD (Fusion HUD, with both magazines) draws in the counter's place and holds its texts at alpha 0.
    const bool show = rounds >= 0 && Number(clip, "alpha", 1) > 0;
    if (show && !FieldOf(*menu.uiMovie, counter, clip, field)) return;
    if (!show && !(counter.GetMember(kField, &field) && field.IsObject())) return;
    HideRightParts(counter, show && !rightGun.load(std::memory_order_relaxed));
    const double alpha = Number(counter, "alpha", 1);
    if (const auto faded = fade.Step(alpha, show ? own : 0); faded != alpha) {
        counter.SetMember("alpha", Value(faded));
        // The game hides a fully faded counter, and shows it again itself when it fades it in.
        if (faded > 0) counter.SetMember("visible", Value(true));
        // Read back: the movie keeps it at its own precision.
        fade.written = Number(counter, "alpha", 1);
    }
    field.SetMember("visible", Value(show));
    if (!show) return;
    const double width = Number(clip, "width");
    field.SetMember("width", Value(width));
    field.SetMember("height", Value(Number(clip, "height")));
    field.SetMember("x", Value(Number(clip, "x") - width - kGap));
    field.SetMember("y", Value(Number(clip, "y")));
    field.SetMember("text", Value(std::format("{:03}", rounds).c_str()));
}

void AdvanceHud(RE::IMenu* menu, float delta, std::uint64_t time)
{
    originalAdvance(menu, delta, time);
    static int shown{ -1 };
    static float left{};
    const int rounds = leftRounds.load(std::memory_order_relaxed);
    if (rounds < 0 && shown < 0) return;
    left = rounds != std::exchange(shown, rounds) ? kHoldSeconds + kFadeSeconds : std::max(0.0F, left - delta);
    Show(*menu, rounds, std::min(1.0F, left / kFadeSeconds));
}
}  // namespace

void Install()
{
    REL::Relocation<std::uintptr_t> table{ RE::VTABLE::HUDMenu[0] };
    // The HUD may already advance on another thread, so the original is stored before the slot is written.
    originalAdvance = reinterpret_cast<Advance>(reinterpret_cast<const std::uintptr_t*>(table.address())[4]);
    table.write_vfunc(4, &AdvanceHud);
}

void Set(int rounds, bool rightHandGun)
{
    rightGun.store(rightHandGun, std::memory_order_relaxed);
    leftRounds.store(rounds, std::memory_order_relaxed);
}
}
