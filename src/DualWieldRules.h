#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>

// Pure dual-wield rules (no RE:: types), unit-tested in tests/tests.cpp.
namespace dw {
// sLeftHandButton's choices: the controller's Set Offhand button in the Pip-Boy (RE::BS_BUTTON_CODE, with View held or
// not). The page uses every other button, and View + X and Y are Fusion HUD's lock and search.
struct PadChoice {
    const char* name;
    std::uint32_t button;
    bool view;
};
inline constexpr PadChoice kPadChoices[]{ { "LB", 0x10100, false }, { "View + A", 0x11000, true }, { "View + LB", 0x10100, true }, { "View + RB", 0x10200, true } };

// Its index; a name that is none of them is LB.
constexpr std::size_t PadChoiceOf(std::string_view name)
{
    for (std::size_t i = 0; i < std::size(kPadChoices); ++i)
        if (name == kPadChoices[i].name) return i;
    return 0;
}

// Inventory includes loaded rounds. Charged ammo counts whole cores, while the magazine counts shots.
constexpr std::uint32_t MagazineRefill(std::uint32_t capacity, std::uint32_t inventory, std::uint32_t otherMagazine, bool charged = false)
{
    if (charged) return inventory > (otherMagazine ? 1U : 0U) ? capacity : 0U;
    return std::min(capacity, inventory > otherMagazine ? inventory - otherMagazine : 0U);
}

constexpr float VatsCost(float right, float left, std::uint32_t burst, std::uint32_t loaded, std::uint32_t queued)
{
    const auto reserved = burst * queued;
    if (loaded <= reserved || !burst) return right;
    return right + left * std::min(loaded - reserved, burst) / burst;
}

struct VatsBurst {
    std::uint32_t afterReload{};

    constexpr bool LeftShot(std::uint8_t before, std::uint8_t after, bool first, bool automatic, std::uint32_t burst)
    {
        if (after >= before) return false;
        if (automatic) return true;
        if (!first) return false;
        // A reload splits a single paid burst into two ranged commands, each with its own first shot.
        if (std::exchange(afterReload, 0U) == before) return false;
        if (before < burst) afterReload = burst - before;
        return true;
    }
};

// A race whose left hand takes a second pistol, by its left equip slot and keywords. Robots have the human hand slots but
// weapons for arms; super mutants have no pistol animations.
template <class HasKeyword>
constexpr bool HoldsPistols(std::uint32_t leftSlot, HasKeyword&& has)
{
    constexpr std::uint32_t kLeftHandSlot = 0x013F43, kActorTypeSuperMutant = 0x06D7B6, kActorTypeRobot = 0x02CB73;
    return leftSlot == kLeftHandSlot && !has(kActorTypeSuperMutant) && !has(kActorTypeRobot);
}

constexpr bool OwnsLeftGun(bool player, bool holdsPistols, bool gun, bool pistol)
{
    return player ? gun : pistol && holdsPistols;
}

constexpr bool SwingClips(bool automatic, bool sword, bool ripper)
{
    return !automatic || (sword && !ripper);
}

// Seconds from one left shot to the next: the weapon's attack delay over its speed, both OMOD-modified
// (TESObjectWEAP::GetAttackDelayTime). A semi-automatic gun's own rate lives in its fire animation, which the left hand
// does not play, so it gets a floor.
constexpr float ShotInterval(float attackDelay, float speed, bool automatic, float semiAutoSeconds)
{
    if (speed > 0) attackDelay /= speed;
    if (automatic) return attackDelay > 0 ? attackDelay : semiAutoSeconds;
    return std::max(attackDelay, semiAutoSeconds);
}

// A hold-to-power gun's charge, 0 to 1: the seconds its trigger has been held (-1: not held) over the seconds to full power.
constexpr float ChargePower(float held, float fullSeconds)
{
    return held > 0 && fullSeconds > 0 ? std::min(held / fullSeconds, 1.0F) : 0.0F;
}

// The left hand is empty and held a weapon a moment ago: what becomes of that weapon.
//   kWait:    no right weapon (the hands are mid-switch, or the player put it away): the next one counts as another.
//   kForget:  the same right weapon is still there, or the engine did not take the left weapon out (`displaced`,
//             FusionFramework's lefthand::Displaced): the player emptied the left hand. With the game paused in the
//             Pip-Boy, the left weapon put away there and a new right one came in one step, and the left one came back.
//   kRestore: another right weapon came and the engine took the left weapon out for it (a right weapon whose slot
//             wants both hands: any gun, a two-handed melee weapon); the left weapon goes back in beside it.
// Two of a kind: the left arm mirrors the right one, animation and all. Guns only: a mirrored melee or unarmed arm
// copied every right-hand swing and punch, so the left hand attacked too; it holds its own grip.
constexpr bool MirrorsRightArm(bool sameKind, bool leftGun)
{
    return sameKind && leftGun;
}

// The left gun's own reload starts (its own animation, Shadow.cpp): not while one runs, only when it would load more
// rounds, and on the reload key or once the magazine is empty. It never reloads the right gun or waits for its reload.
constexpr bool LeftReloads(bool reloading, std::uint32_t magazine, std::uint32_t refill, bool reloadKey)
{
    return !reloading && refill > magazine && (reloadKey || magazine == 0);
}

// A reload both hands authored is one move only when both guns need it, by the same test each has alone (the key, or run
// dry). With one gun empty only that one reloads.
constexpr bool ReloadsTogether(std::uint32_t left, std::uint32_t leftRefill, std::uint32_t right, std::uint32_t rightRefill, bool reloadKey)
{
    return LeftReloads(false, left, leftRefill, reloadKey) && LeftReloads(false, right, rightRefill, reloadKey);
}

// The left gun's fire state (its own animation's, from attackStart) ends with its own attackRelease, as the engine
// sends the right gun's on the trigger's release; the actor's is never the shadow's, and without one an automatic
// looped its fire. It ends at once when `stopped`: the player let go of the trigger, or the gun ran dry. An NPC has no
// trigger, and its left gun fires half a beat after each right shot, so its ends once that gun has not fired for one
// and a half shot intervals; so does a held trigger whose shots stopped for any other reason.
constexpr bool LeftFireEnds(bool stopped, float sinceShot, float interval)
{
    return stopped || sinceShot > 1.5F * interval;
}

// The graph events the engine starts and ends a gun's fire with, which the left gun's own animation gets too (in game,
// the player's own guns): a charging automatic (minigun) spins up in its graph before its first WeaponFire,
// a hold-to-power gun (Gauss rifle) charges until its release.
struct FireEvents {
    std::string_view start, release;
};
constexpr FireEvents FireEventsOf(bool automatic, bool charging, bool holdToPower)
{
    if (holdToPower) return { "attackStartChargingHold", "attackReleaseChargingHold" };
    if (automatic && charging) return { "attackStartAutoCharge", "attackReleaseCharge" };
    return { automatic ? "attackStartAuto" : "attackStart", "attackRelease" };
}

// A held left automatic on its own animation fires on that animation's WeaponFire, once per loop of its automatic fire,
// as the engine fires the right gun. The trigger's first shot goes at the press, and the loop's first WeaponFire is that
// shot (`skip`). Until the loop has fired a shot of its own (`looping`; a subgraph with no automatic fire never does),
// the attack delay's timer fires one each time it runs out (`timerDue`). The shots to fire this tick:
struct LoopShots {
    bool skip{}, looping{};
};
constexpr std::uint32_t AutoShots(std::uint32_t weaponFires, bool timerDue, LoopShots& loop)
{
    if (weaponFires && std::exchange(loop.skip, false)) --weaponFires;
    loop.looping = loop.looping || weaponFires > 0;
    return loop.looping ? weaponFires : timerDue ? 1U : 0U;
}

// Whether this NPC is one of the `percent` in a hundred that carry a second pistol. By its id, so it is the same NPC on
// every draw and after a load.
constexpr bool CarriesSecondPistol(std::uint32_t id, std::uint32_t percent)
{
    id = (id ^ (id >> 16)) * 0x45D9F3BU;
    id = (id ^ (id >> 16)) * 0x45D9F3BU;
    return (id ^ (id >> 16)) % 100 < percent;
}

// The shots a hand's aim model counted since it read `before` (AimModel::continuousShots, which the engine sets back to 0
// once the hand stops firing).
constexpr std::uint32_t NewShots(std::uint32_t before, std::uint32_t now)
{
    return now >= before ? now - before : now;
}

enum class LeftFate : std::uint8_t { kWait, kForget, kRestore };
// `rightPairs`: the right hand holds a weapon the left one may stand beside. A weapon that takes both hands keeps it waiting.
constexpr LeftFate LeftWeaponFate(bool rightPairs, bool displaced)
{
    return !rightPairs ? LeftFate::kWait : displaced ? LeftFate::kRestore : LeftFate::kForget;
}

inline constexpr std::string_view kRightGunEvent = "PrimaryAttack";
inline constexpr std::string_view kLeftGunEvent = "SecondaryAttack";

// The attack event a mouse button's press goes on as while two guns are held: the left button (0) is the left gun's
// trigger, the right button (1) the right gun's. `swapped` (FusionFramework's [Controls] bSwapMouseButtons) is the
// engine's own order, the right hand on the left button. Empty: not a mouse attack button, the event stays as it is. A controller's triggers
// already sit on the hands' own sides.
constexpr std::string_view MouseAttack(std::int32_t button, std::string_view event, bool swapped = false)
{
    if (event != kRightGunEvent && event != kLeftGunEvent) return {};
    if (button != 0 && button != 1) return {};
    return (button == 0) != swapped ? kLeftGunEvent : kRightGunEvent;
}

// A hand spell (Northern Fables) splits the hands the way a second weapon does, and the mouse buttons then go by the
// hand as well (the right button did not cast the right hand's spell). Beside a right-hand weapon
// only a left spell counts, and only when that weapon pairs: the weapons the left hand comes off for a spell
// (DualWield.cpp Update), a rifle among them, not a heavy weapon while bHeavyWeapons is off. The engine keeps a spell
// in its slot when a weapon is equipped after it.
// A charged spell was let go this tick (its throw starts): the caster reaches its cast state from charging or ready,
// or went from ready to nothing between two ticks. A held spell passes through the cast state at its press: no throw.
// MagicCaster states: 0 idle, 1 request, 2 charge, 3 ready, 4 cast.
// iReloadPenalty: the step at or below the value, of 0, 25, 50, 75 and 100 percent.
constexpr std::int64_t ReloadPenaltyPercent(std::int64_t value)
{
    return value <= 0 ? 0 : value >= 100 ? 100 : value / 25 * 25;
}

constexpr bool SpellLetGo(std::int32_t before, std::int32_t state)
{
    return (state == 4 && (before == 2 || before == 3)) || (before == 3 && state <= 1);
}

constexpr bool SpellSplitsHands(bool rightWeapon, bool rightPairs, bool leftSpell, bool rightSpell)
{
    return rightWeapon ? rightPairs && leftSpell : leftSpell || rightSpell;
}

// Graph event names, as the engine's BSFixedString compares them.
constexpr bool SameName(std::string_view a, std::string_view b)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

// The right gun's own shots and reloads: the left arm's own animation (Shadow.cpp) never gets them, or the left arm
// fires, reloads and freezes with the right gun; the left gun's own go there instead.
inline constexpr std::string_view kRightGunGraphEvents[]{ "attackStart", "attackStartAuto", "attackRelease", "attackStop", "fireSingle", "weaponFire",
    "reloadStart", "boltChargeStart", "attackStartAutoCharge", "attackReleaseCharge", "attackStartChargingHold", "attackReleaseChargingHold" };

constexpr bool RightGunGraphEvent(std::string_view event)
{
    return std::ranges::any_of(kRightGunGraphEvents, [&](std::string_view entry) { return SameName(entry, event); });
}

// An item in the actor's hand for an animation (a stimpak, a Stealth Boy): the graph's events that put it there and
// take it away (in game, both views: AnimObjLoad first, AnimObjUnequip and IdleStop at the end). 1 = in hand, -1 = gone,
// 0 = neither.
constexpr int ItemInHandEvent(std::string_view event)
{
    if (SameName(event, "AnimObjLoad")) return 1;
    return SameName(event, "AnimObjUnequip") || SameName(event, "IdleStop") ? -1 : 0;
}

// A held melee attack button's next power attack is due, on the engine's own timing (AttackBlockHandler::
// HandlePowerAttacks): the first once the hold passes fInitialPowerAttackDelay, each next one fSubsequentPowerAttackDelay
// after the one before. `done`: this hold's power attacks so far.
constexpr bool PowerAttackDue(float held, std::uint32_t done, float initial, float subsequent)
{
    if (done) held -= initial;
    if (done > 1) held -= static_cast<float>(done - 1) * subsequent;
    return held > (done ? subsequent : initial);
}

// Both attack buttons held past the power attack delay, with a melee weapon (fists too) in either hand: the hands guard
// instead, until either is let go. A quick press of both attacks with both; one held alone is that hand's power attack.
// Two guns fire.
constexpr bool Guards(bool melee, bool leftHeld, bool rightHeld, float leftSeconds, float rightSeconds, float delay)
{
    return melee && leftHeld && rightHeld && std::min(leftSeconds, rightSeconds) > delay;
}

// The right hand's melee attack (meleeattackStart, meleeattackPowerStart...), a gun's bash too.
constexpr bool MeleeAttackEvent(std::string_view event)
{
    return event.size() > 11 && SameName(event.substr(0, 11), "meleeattack");
}

// A clip sound the left hand's own graph plays: its weapon's (spin-up, reload, equip). The rest comes from the right hand's
// graph in the same moment (idles, sprint rattle, throws, bashes).
constexpr bool LeftHandSound(std::string_view sound)
{
    constexpr std::string_view shared[]{ "WPNIdle", "WPNSprint", "WPNGrenade", "WPNMine", "WPNMelee" };
    return sound.size() > 3 && SameName(sound.substr(0, 3), "WPN") &&
        std::ranges::none_of(shared, [&](std::string_view entry) { return SameName(sound.substr(0, entry.size()), entry); });
}

// Authored hands (FusionFramework clipswap): beside a clip a weapon subgraph plays, "<stem>_l.hkx" plays on the left
// hand's own graph (the shadow) and "<stem>_r.hkx" on the actor's while it holds two weapons. An action is a kind of
// clip, told by its stem or by the graph event that starts it.
enum class Action : std::uint8_t { kNone, kReload, kFire, kMelee };
inline constexpr std::string_view kLeftSuffix = "_l", kRightSuffix = "_r";

constexpr bool Contains(std::string_view text, std::string_view part)
{
    for (std::size_t at = 0; at + part.size() <= text.size(); ++at)
        if (SameName(text.substr(at, part.size()), part)) return true;
    return false;
}

constexpr Action ActionOfClip(std::string_view stem)
{
    if (Contains(stem, "reload")) return Action::kReload;
    if (Contains(stem, "melee") || Contains(stem, "bash") || Contains(stem, "attack")) return Action::kMelee;
    if (Contains(stem, "fire")) return Action::kFire;
    return Action::kNone;
}

// `melee`: the hand that sent it holds a melee weapon, whose attacks are its swings.
constexpr Action ActionOfEvent(std::string_view event, bool melee)
{
    if (Contains(event, "reload")) return Action::kReload;
    if (Contains(event, "bash") || Contains(event, "melee")) return Action::kMelee;
    if (Contains(event, "attack") || Contains(event, "fire") || Contains(event, "boltCharge")) return melee ? Action::kMelee : Action::kFire;
    return Action::kNone;
}

constexpr std::uint32_t Bit(Action action)
{
    return action == Action::kNone ? 0U : 1U << std::to_underlying(action);
}

// The actions both hands authored, as Bit()s: a clip of the action with a twin in each hand's graph. Such a move is
// one two-handed move: it starts on both graphs on the same frame and the left one's clip time follows the right's.
template <class Stems>
constexpr std::uint32_t PairedActions(const Stems& left, const Stems& right)
{
    std::uint32_t out = 0;
    for (const auto& stem : left)
        if (std::ranges::any_of(right, [&](const auto& other) { return SameName(other, stem); })) out |= Bit(ActionOfClip(stem));
    return out;
}

// A clip the shadow plays, in the order they started.
struct HandClip {
    Action action{};
    bool twin{}, additive{};
    float time{};
};

// What the left arm shows: the mirror of the shadow's right arm, the shadow's own left arm, or the pose it stood in
// before the "_l" clip. The last is for the graph's blends into and out of that clip, whose Weapon bone is neither
// hand's then.
enum class LeftArm : std::uint8_t { kMirror, kOwn, kHold };

// The graph blends a reload in over 0.25 s from a pose with the left hand at the right gun: the arm waits for most of it.
inline constexpr float kReloadBlendsIn = 0.1F;

// The newest shot, reload or attack decides by its own "_l" twin, whatever idles and movement play beside it, until it
// sends its end event (`actionOver`: the graph then blends back to the rest clips). At rest the arm is the shadow's own
// only with a twin for every idle and movement clip. Additive layers never count.
template <class Clips>
constexpr LeftArm LeftArmOf(const Clips& playing, bool actionOver)
{
    const HandClip* action{};
    bool rest = false, restTwins = true, actionTwin = false;
    for (const HandClip& clip : playing) {
        if (clip.additive) continue;
        if (clip.action != Action::kNone) {
            action = &clip;
            actionTwin = actionTwin || clip.twin;
        } else {
            rest = true;
            restTwins = restTwins && clip.twin;
        }
    }
    const bool restOwn = rest && restTwins;
    const bool settled = restOwn || !action || action->action != Action::kReload || action->time >= kReloadBlendsIn;
    if (!action || actionOver ? restOwn : action->twin && settled) return LeftArm::kOwn;
    return actionTwin ? LeftArm::kHold : LeftArm::kMirror;
}

// The graph events after which a shot, reload or attack blends back to the rest pose.
constexpr bool EndsAction(std::string_view event)
{
    return SameName(event, "reloadEnd") || SameName(event, "00NextClip") || SameName(event, "attackEnd") || SameName(event, "attackStop");
}

// A pair's left clip, at the step before the shadow's update of `delta` seconds, so that after it the left clip stands
// where the right one does; a shorter left clip holds its last frame.
constexpr float LockedTime(float rightTime, float leftDuration, float delta)
{
    const float target = leftDuration > 0 && rightTime > leftDuration ? leftDuration : rightTime;
    return target > delta ? target - delta : 0.0F;
}

// The game's ammo counter fades by stepping its own alpha. While the left count has something to show (`own`) the counter
// is held at least that bright, and afterwards goes back to where the game had left it.
struct CounterFade {
    double written{ -1 };  // what the counter reads after our write, -1 when its alpha is the game's
    double game{};

    // `alpha` is the counter's now; the return value is what it should be.
    constexpr double Step(double alpha, double own)
    {
        if (written < 0 || alpha != written) game = alpha;
        const double shown = std::max(game, own);
        if (shown == game) written = -1;
        return shown;
    }
};
}
