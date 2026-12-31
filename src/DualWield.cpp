#include "pch.h"
#include "DualWield.h"
#include "DualWieldRules.h"
#include "GameIDs.h"
#include "Grips.h"
#include "LeftClip.h"
#include "Pose.h"
#include "Shadow.h"
#include "UiText.h"

#include "fusionframework/ActorUpdate.h"
#include "fusionframework/Config.h"
#include "fusionframework/Hooks.h"
#include "fusionframework/InputHandlers.h"
#include "fusionframework/LeftHand.h"
#include "fusionframework/MouseButtons.h"
#include "fusionframework/PluginToml.h"
#include "fusionframework/Task.h"
#include "fusionui/Keybindings.h"
#include "fusionui/fo4/MenuRefs.h"

#include <atomic>
#include <chrono>
#include <thread>
#include <unordered_map>

// A weapon in each hand. The right one stays FO4's own: its animations, trigger and reload. The left one is equip
// index 1: a gun there has its own magazine, muzzle and aim model and fires through TESObjectWEAP::Fire, a melee
// weapon hits through the engine's own hit handler (in game, 1.11.240). This file gives the left weapon a
// trigger and a reload; Pose.cpp holds it; FusionFramework's left-hand service equips it.
namespace dw {
namespace {

namespace lefthand = fusionframework::lefthand;
using lefthand::kLeftIndex;
using lefthand::kRightIndex;
using Clock = std::chrono::steady_clock;

constexpr unsigned char kShipped[] = {
#include "B21_DualWield.toml.h"
};
const std::string_view kShippedText{ reinterpret_cast<const char*>(kShipped), sizeof(kShipped) };

struct Settings {
    std::uint32_t leftHandKey{ 0x47 };
    PadChoice leftHandButton{ kPadChoices[0] };
    bool toggleKey{};
    bool notifications{ true };
    bool npcs{ true };
    bool companions{ true };
    std::uint32_t secondPistolChance{ 25 };
    bool heavyWeapons{ true };
    bool logInput{};
    float semiAutoSeconds{ 0.2F };
    float raiseSeconds{ 0.15F };
    float reloadPenalty{ 1.25F };
    pose::Tuning pose;
};
Settings settings;
bool enabled{};
RE::BGSKeyword* pistolKeyword{};
RE::TESFaction* settlers{};  // WorkshopNPCFaction
// Heavy guns carried on the shoulder (missile launcher, Fat Man, Broadsider) and at the hip (minigun, Gatling laser,
// flamer, Cryolator, Junk Jet): Fallout4.esm's WeaponType keywords.
constexpr std::uint32_t kShoulderIDs[]{ 0x22575B, 0x22575C, 0x225766 };
constexpr std::uint32_t kHipIDs[]{ 0x22575D, 0x22575E, 0x225760, 0x22575F, 0x225763 };
RE::BGSKeyword* shoulderKeywords[std::size(kShoulderIDs)]{};
RE::BGSKeyword* hipKeywords[std::size(kHipIDs)]{};
// WeaponTypeHeavyGun, what Heavy Gunner goes by: a heavy gun of a DLC or mod has it too.
RE::BGSKeyword* heavyKeyword{};
// The melee weapon this mod put in the player's left hand. Another mod's (Northern Fables' swords) is left to it.
const RE::TESForm* ourMelee{};
// Seconds the left gun's own reload takes when the right hand has no reload to ride on.
constexpr float kOwnReloadSeconds = 1.5F;
// The left gun's own animation (Shadow.cpp) loads it on its clip's ReloadComplete; should that not come, the rounds go
// in after this many seconds (times the penalty) anyway. shortcut: a fixed cap, not the clip's length; read the clip's
// if a left reload ever runs longer.
constexpr float kShadowReloadSeconds = 4.5F;
// How long the casting arm stays thrust out after a spell is let go: the caster's cast state can be over in a frame.
constexpr float kReleaseSeconds = 0.3F;
// Third person, beside a melee weapon: how long the left gun stays up after its last shot.
constexpr float kAlertSeconds = 3.0F;
// A charging-attack left gun (minigun) on its own animation: its fire loop's first WeaponFire comes after the spin-up
// (about 0.9 s for the right-hand minigun, in game);
// until then the fire stays on, and after this long with none the attack delay's timer fires. shortcut: one spin-up
// for every such gun, not its clip's; read the clip's if a gun spins up longer.
constexpr float kSpinUpSeconds = 1.5F;

// Game thread only.
struct Wielder {
    float cooldown{};               // seconds until the left gun may fire again
    bool reloading{};               // the engine's reload is running
    bool bothReload{};              // that reload loads the left gun too (asked for, not the right gun run dry)
    bool raising{};                 // the guns were told to come up for the shot that waits
    float reload{};                 // seconds left of the left gun's own reload
    float strike{};                 // seconds until the left melee weapon's swing lands
    float alert{};                  // seconds the left gun stays up beside a melee weapon
    std::uint32_t rightAtReload{};  // the right magazine when it began
    std::uint32_t rightSeen{};      // NPCs: the right magazine last tick
    std::uint32_t rightRounds{};    // the right magazine last tick, to see its shots
    float follow{ -1 };             // NPCs: seconds until the left gun answers a right shot; negative = none due
    std::uint32_t leftShots{};      // NPCs: left shots fired, for the state dump
    float sinceShot{ -1 };          // seconds since the left gun's last shot; negative = its fire state has ended
    float shotInterval{};           // the spacing of its shots, to see them stop
    bool autoFire{};                // the player's left automatic fires on its own animation's shots (AutoShots)
    LoopShots loop{};
    VatsBurst vatsBurst{};
    float charge{ -1 };             // seconds a hold-to-power left gun (Gauss rifle) has been held; negative = not charging
    std::string_view release{ "attackRelease" };  // the graph event its fire ends with (FireEventsOf)
    std::uint64_t tick{};           // the last tick that saw this actor
    const void* weapon{};           // the left weapon these timers belong to: its instance data, else its form
    const RE::NiAVObject* leftParts[2]{};  // the left weapon's 3D whose part nodes were renamed, third and first person
};
std::unordered_map<std::uint32_t, Wielder> wielders;
// The player's left hand has swung and the engine still has it attacking (EndLeftSwing).
bool leftSwung{};
// The player's reload key (or the left gun's own ask): seconds the engine reload it starts still counts as one for
// both guns. The right gun run dry reloads only itself.
float bothReloadAsked{};
// NPCs: the pair a left-hand equip was last tried with, one try per drawn gun.
struct Tried {
    const RE::TESForm* right{};
    const RE::TESForm* left{};
};
std::unordered_map<std::uint32_t, Tried> tried;
std::uint64_t tickCount{};
// The player's left weapon as last held and its magazine. The engine empties the left
// hand when the right hand takes a weapon whose slot wants both hands (any gun, a two-handed melee weapon; in game):
// the left weapon then goes back in beside the new one, or beside the next one that pairs when the new one takes both
// hands (Pairs).
struct Kept {
    RE::TESBoundObject* left{};
    std::uint32_t rounds{};
    RE::BSTSmartPointer<RE::TBO_InstanceData> instance;  // which copy: two modified copies share the base form
    bool unequipped{};  // this mod emptied the left hand while the right was empty, which FusionFramework does not mark displaced
};
Kept kept;
// What the key in play last put away. FusionFramework's offhand is not saved, so a weapon held since the save was loaded
// would not come back without it.
Kept putAway;
// The player's left trigger and reload tap. The input hooks and the tick both run on the game thread.
struct Trigger {
    bool held{}, pressed{}, reload{};
    bool waited{};  // bLogInput: the press that waits was logged
    float heldSeconds{};      // how long the held button has been down
    std::uint32_t powers{};   // the power attacks this hold tried (PowerAttackDue)
    bool guarded{};           // this hold guarded: it power attacks no more
};
Trigger trigger;

// bLogInput: what became of each attack click.
template <class... Args>
void Click(spdlog::format_string_t<Args...> text, Args&&... args)
{
    if (settings.logInput) spdlog::info(text, std::forward<Args>(args)...);
}

// The equip indices of the actor's weapons in the engine's own order.
std::string WeaponOrder(const RE::Actor& actor)
{
    std::string out;
    auto* data = actor.currentProcess ? actor.currentProcess->middleHigh : nullptr;
    if (!data) return out;
    RE::BSAutoLock guard(data->equippedItemsLock);
    for (const auto& item : data->equippedItems)
        if (item.item.object && item.item.object->Is(RE::ENUM_FORM_ID::kWEAP)) out += std::to_string(item.equipIndex.index);
    return out;
}

// bLogInput: what hides the left weapon, if anything: the first culled node from its 3D up, per skeleton ("-" = none,
// "no 3D"). The 3D sits in HumanRace's shield biped object (29), where FusionFramework's left hand puts it.
std::string LeftCull(const RE::Actor& actor)
{
    std::string out;
    for (const bool firstPerson : { true, false }) {
        const auto& biped = actor.GetBiped(firstPerson);
        const auto* object = biped ? biped->GetBipObject(static_cast<RE::BIPED_OBJECT>(29)) : nullptr;
        const RE::NiAVObject* node = object ? object->partClone.get() : nullptr;
        std::string_view found = node ? "-" : "no 3D";
        for (; node; node = node->parent)
            if (node->GetAppCulled()) {
                found = node->name.c_str();
                break;
            }
        out += std::format("{}{} {}", firstPerson ? "1st " : ", 3rd ", found, "");
    }
    return out;
}

bool IsPlayer(const RE::Actor& actor)
{
    return &actor == RE::PlayerCharacter::GetSingleton();
}

// The headlamp hangs on the first light node the game meets in the player's body; it looks no further. The left arm comes
// before the head, so the node a minigun's barrels glow by, in the left hand, left a lamp at the player's feet instead.
// The left weapon is out of the body while the game looks.
void (*originalShowPipboyLight)(RE::PlayerCharacter*, bool, bool){};
void ShowPipboyLight(RE::PlayerCharacter* player, bool show, bool skipEffects)
{
    const auto& biped = player->GetBiped(false);
    const auto* object = biped ? biped->GetBipObject(static_cast<RE::BIPED_OBJECT>(29)) : nullptr;
    auto* clone = object ? object->partClone.get() : nullptr;
    RE::NiPointer<RE::NiAVObject>* place{};
    if (auto* hand = clone ? clone->parent : nullptr)
        for (auto& child : hand->children)
            if (child.get() == clone) place = &child;
    RE::NiPointer<RE::NiAVObject> away;
    if (place) std::swap(*place, away);
    originalShowPipboyLight(player, show, skipEffects);
    if (place) std::swap(*place, away);
}

// The children of `node`, all the way down, whose names begin "Weapon" get ":Left" behind them.
std::uint32_t OwnNames(RE::NiNode& node)
{
    std::uint32_t renamed = 0;
    for (auto& child : node.children) {
        if (!child) continue;
        // The shadow may have bound the left weapon's graph to this 3D first (Shadow.cpp Rename).
        if (const std::string_view name(child->name.c_str()); name.starts_with("Weapon") && !name.ends_with(":Left")) {
            child->name = RE::BSFixedString(std::format("{}:Left", child->name.c_str()).c_str());
            ++renamed;
        }
        if (auto* inner = child->IsNode()) renamed += OwnNames(*inner);
    }
    return renamed;
}

// The game fades a weapon with the whole body and leaves the fade of the weapon's own nodes at 0. A mod that shows the
// body in first person takes what is not under "Weapon" for a part of the body and fades it by the nearest node: the left
// gun was not drawn until a load.
void ShowOwnFades(RE::NiAVObject& root)
{
    RE::BSVisit::TraverseScenegraphObjects(&root, [](RE::NiAVObject* object) {
        if (auto* fade = object->IsFadeNode()) fade->currentFade = fade->currentDecalFade = 1.0F;
        return RE::BSVisitControl::kContinue;
    });
}

// A weapon's moving parts hang under nodes named after the weapon rig's bones (WeaponBolt, WeaponMagazine, WeaponTrigger...).
// A weapon's animation graph is bound either to the weapon's own 3D or to the actor's whole skeleton
// (BipedAnim::CreateAnimationGraphManagerHolder, by an extra data flag on the 3D), and finds the nodes it moves by
// name: bound to the skeleton, the right-hand weapon's graph took the left weapon's. The left gun's slide, magazine and
// trigger then sat where the right weapon's clips put them and moved with every right-hand attack (in game:
// a 10mm in the left hand, the right hand from a knife to a switchblade). The left weapon's part nodes get
// names of their own, once per 3D; nothing animates them.
void OwnLeftParts(RE::Actor& actor, const RE::NiAVObject* seen[2])
{
    for (const bool firstPerson : { false, true }) {
        const auto& biped = actor.GetBiped(firstPerson);
        auto* object = biped ? biped->GetBipObject(static_cast<RE::BIPED_OBJECT>(29)) : nullptr;
        auto* clone = object ? object->partClone.get() : nullptr;
        if (std::exchange(seen[firstPerson], clone) == clone || !clone) continue;
        if (firstPerson) ShowOwnFades(*clone);
        auto* node = clone->IsNode();
        if (const auto renamed = node ? OwnNames(*node) : 0U)
            spdlog::info("state: {:08X} left weapon 3D ({}): {} part nodes named its own", actor.GetFormID(), firstPerson ? "1st" : "3rd", renamed);
    }
}

// The engine keeps the lights of one weapon for the player: attaching any weapon empties `playerLights` first, so the
// gun in the other hand lost its own (a minigun's barrels glow by one). They stay in the scene; only the list loses them.
void KeepGunLights(RE::PlayerCharacter& player)
{
    constexpr auto first = std::to_underlying(RE::BIPED_OBJECT::kWeaponHand), last = std::to_underlying(RE::BIPED_OBJECT::kWeaponMine);
    static std::array<const void*, 2 * (last - first + 2) + 1> seen{};
    auto now = decltype(seen){};
    std::vector<std::pair<RE::NiAVObject*, bool>> clones;
    std::size_t at = 0;
    for (const bool firstPerson : { false, true }) {
        const auto& biped = player.GetBiped(firstPerson);
        const auto take = [&](int slot) {
            auto* object = biped ? biped->GetBipObject(static_cast<RE::BIPED_OBJECT>(slot)) : nullptr;
            auto* clone = object ? object->partClone.get() : nullptr;
            now[at++] = clone;
            if (clone) clones.emplace_back(clone, firstPerson);
        };
        take(29);
        for (int slot = first; slot <= last; ++slot) take(slot);
    }
    auto& lights = player.playerLights;
    now[at] = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(lights.size()));
    if (now == seen) return;
    for (const auto& [clone, firstPerson] : clones)
        RE::BSVisit::TraverseScenegraphObjects(clone, [&](RE::NiAVObject* object) {
            if (auto* light = object->IsLight(); light && std::ranges::none_of(lights, [&](const auto& entry) { return entry.first.get() == light; }))
                lights.push_back({ RE::NiPointer<RE::NiLight>(light), firstPerson });
            return RE::BSVisitControl::kContinue;
        });
    now[at] = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(lights.size()));
    seen = now;
}

const RE::TESObjectWEAP::InstanceData* Data(const RE::BGSObjectInstance& item)
{
    const auto* weapon = item.object ? item.object->As<RE::TESObjectWEAP>() : nullptr;
    if (!weapon) return nullptr;
    const auto* data = static_cast<const RE::TESObjectWEAP::InstanceData*>(item.instanceData.get());
    return data ? data : &weapon->weaponData;
}

// Two guns reload slower: while the player holds two, the right gun's own reload speed (its instance data, read when a
// reload starts; the left gun's reload rides on it) is divided by the penalty, and put back after. FO4 has no reload
// speed actor value (WeapReloadSpeedMult is Skyrim's: the earlier modifier never applied), and setting the animation's
// ReloadSpeedMult mid-reload left reloads unfinished.
struct {
    RE::TESObjectWEAP::InstanceData* data{};
    RE::BSTSmartPointer<RE::TBO_InstanceData> hold;  // keeps an item's own instance data alive until it is put back
    float from{};
} slowed;
void SlowReloads(RE::Actor& player, bool on)
{
    const auto right = on ? lefthand::Equipped(player, kRightIndex) : RE::BGSObjectInstance{ nullptr, nullptr };
    // Never the base form's data, which every actor whose gun has no instance data reads too.
    // shortcut: a right gun without instance data reloads at full speed; slow the player's reload itself if that matters.
    auto* data = right.instanceData ? const_cast<RE::TESObjectWEAP::InstanceData*>(Data(right)) : nullptr;
    if (data == slowed.data) return;
    if (slowed.data) slowed.data->reloadSpeed = slowed.from;
    slowed = { data, right.instanceData, data ? data->reloadSpeed : 0.0F };
    if (data) data->reloadSpeed /= settings.reloadPenalty;
}

// A gun made for one hand: FO4's pistol keyword, on the form or put on the instance by its grip.
bool Pistol(const RE::TESForm* form, const RE::TBO_InstanceData* instance)
{
    const auto* weapon = form ? form->As<RE::TESObjectWEAP>() : nullptr;
    if (!weapon || !pistolKeyword) return false;
    const auto* data = instance ? static_cast<const RE::TESObjectWEAP::InstanceData*>(instance) : &weapon->weaponData;
    return data->type.get() == RE::WEAPON_TYPE::kGun && static_cast<const RE::BGSKeywordForm*>(weapon)->HasKeyword(pistolKeyword, instance);
}

bool Pistol(const RE::BGSObjectInstance& item)
{
    return Pistol(item.object, item.instanceData.get());
}

// The hand (0 left, 1 right) holds a spell its trigger casts (Northern Fables' rule: a spell with a casting type).
bool SpellHand(const RE::Actor& actor, std::uint32_t hand = 0)
{
    const auto* spell = actor.selectedSpell[hand];
    return spell && spell->GetFormType() == RE::ENUM_FORM_ID::kSPEL && static_cast<int>(spell->GetCastingType()) != 0;
}

// The game is paused while the Pip-Boy is up, so this is last seen on its way up and next on its way down.
// What the player's left-hand spell is doing, for the arm that holds it beside a weapon. The weapon's graph has no
// cast animation; the engine's caster says where the cast is.
std::int32_t CasterState(const RE::Actor& actor, std::uint32_t hand)
{
    const auto* caster = actor.magicCasters[hand];
    return caster ? *reinterpret_cast<const std::int32_t*>(reinterpret_cast<const std::byte*>(caster) + ids::kCasterState) : ids::kCasterIdle;
}

std::int32_t LeftCasterState(const RE::Actor& actor)
{
    return CasterState(actor, 0);
}

pose::Casting PlayerCasting(const RE::Actor& actor, float seconds)
{
    static std::int32_t seen{};
    static float release{};
    const auto state = LeftCasterState(actor);
    if (SpellLetGo(seen, state)) release = kReleaseSeconds;
    seen = state;
    if (release > 0) {
        release -= seconds;
        return pose::Casting::kRelease;
    }
    if (state == ids::kCasterCharge || state == ids::kCasterReady) return pose::Casting::kCharge;
    // A held spell: its cast state at the press, then finding targets or concentrating.
    return state >= ids::kCasterCast ? pose::Casting::kStream : pose::Casting::kNone;
}

bool PipboyUp()
{
    auto* pipboy = RE::PipboyManager::GetSingleton();
    return pipboy && (pipboy->pipboyOpening || pipboy->pipboyRaising || pipboy->pipboyClosing || pipboy->QPipboyActive());
}

// How the game holds the item: what tells two of a kind (the left arm mirrors the right) from a pair where the left
// hand needs its own grip.
grips::Kind KindOf(const RE::BGSObjectInstance& item)
{
    using enum grips::Kind;
    const auto* data = Data(item);
    if (!data) return kNone;
    const auto has = [&](std::span<RE::BGSKeyword* const> keywords) {
        const auto* form = static_cast<const RE::BGSKeywordForm*>(item.object->As<RE::TESObjectWEAP>());
        return std::ranges::any_of(keywords, [&](auto* keyword) { return keyword && form->HasKeyword(keyword, item.instanceData.get()); });
    };
    switch (data->type.get()) {
    case RE::WEAPON_TYPE::kGun: return Pistol(item) ? kPistol : has(shoulderKeywords) ? kShoulder : has(hipKeywords) ? kHip : kRifle;
    case RE::WEAPON_TYPE::kHandToHand: return kUnarmed;
    case RE::WEAPON_TYPE::kOneHandSword:
    case RE::WEAPON_TYPE::kOneHandDagger:
    case RE::WEAPON_TYPE::kOneHandAxe:
    case RE::WEAPON_TYPE::kOneHandMace: return kMelee1H;
    case RE::WEAPON_TYPE::kTwoHandSword:
    case RE::WEAPON_TYPE::kTwoHandAxe: return kMelee2H;
    default: return kNone;
    }
}

bool Heavy(const RE::BGSObjectInstance& item)
{
    const auto kind = KindOf(item);
    if (kind == grips::Kind::kShoulder || kind == grips::Kind::kHip) return true;
    const auto* form = kind != grips::Kind::kNone ? static_cast<const RE::BGSKeywordForm*>(item.object->As<RE::TESObjectWEAP>()) : nullptr;
    return form && heavyKeyword && form->HasKeyword(heavyKeyword, item.instanceData.get());
}

// A weapon one hand may hold while the other hand holds a weapon or a spell: any, heavy guns only with bHeavyWeapons.
bool Pairs(const RE::BGSObjectInstance& item)
{
    return KindOf(item) != grips::Kind::kNone && (settings.heavyWeapons || !Heavy(item));
}

bool Gun(const RE::BGSObjectInstance& item)
{
    const auto* data = Data(item);
    return data && data->type.get() == RE::WEAPON_TYPE::kGun;
}

std::uint32_t Magazine(RE::Actor& actor, std::uint32_t index)
{
    return actor.GetCurrentAmmoCount(RE::BGSEquipIndex{ index });
}

// Rounds a reload can put in the hand's magazine now.
std::uint32_t Refill(RE::Actor& actor, std::uint32_t index)
{
    const auto* data = Data(lefthand::Equipped(actor, index));
    if (!data || !data->ammo) return 0;
    // Only the player's guns use up rounds (Actor::ShouldUseAmmo).
    if (!IsPlayer(actor)) return data->ammoCapacity;
    const std::uint32_t otherIndex = index == kLeftIndex ? kRightIndex : kLeftIndex;
    const auto* other = Data(lefthand::Equipped(actor, otherIndex));
    const auto reserved = other && other->ammo == data->ammo ? Magazine(actor, otherIndex) : 0;
    return MagazineRefill(data->ammoCapacity, actor.GetInventoryObjectCount(data->ammo), reserved, data->ammo->data.health != 0);
}

bool Charged(const RE::BGSObjectInstance& item)
{
    const auto* data = Data(item);
    return data && data->ammo && data->ammo->data.health;
}

void LoadLeft(RE::Actor& actor)
{
    const auto rounds = Refill(actor, kLeftIndex);
    const auto left = lefthand::Equipped(actor, kLeftIndex);
    // Only the engine knows the selected core's remaining charge and the player's perk multiplier.
    if (rounds && IsPlayer(actor) && Charged(left)) {
        // Switching the equipped core can clear the right hand's count even on a left-only reload.
        const auto right = Magazine(actor, kRightIndex);
        actor.ReloadWeapon({ left.object->As<RE::TESObjectWEAP>(), left.instanceData.get() }, RE::BGSEquipIndex{ kLeftIndex });
        if (Magazine(actor, kRightIndex) != right) actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kRightIndex }, right);
    } else {
        actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kLeftIndex }, rounds);
    }
}

// Both guns draw from the same worn core. Its removal clears index 0, even mid-burst when both
// magazines still have shots. Let the engine select the next core and keep only the shots already loaded.
thread_local std::uint32_t rightBeforeCoreShot{};
thread_local bool firingBeforeCoreShot{};
std::atomic<const RE::TESForm*> interruptedBurst{};

void BeforeAmmo(RE::Actor& actor, const RE::BGSObjectInstance* item, std::uint32_t, std::uint32_t&)
{
    rightBeforeCoreShot = IsPlayer(actor) && item && Charged(*item) ? Magazine(actor, kRightIndex) : 0;
    firingBeforeCoreShot = rightBeforeCoreShot && (actor.gunState == RE::GUN_STATE::kFire || actor.gunState == RE::GUN_STATE::kFireSighted);
}

void AfterAmmo(RE::Actor& actor, const RE::BGSObjectInstance*, std::uint32_t index, std::uint32_t, std::uint32_t remaining)
{
    const auto before = std::exchange(rightBeforeCoreShot, 0U);
    if (!before || Magazine(actor, kRightIndex)) return;
    const auto right = lefthand::Equipped(actor, kRightIndex);
    const auto left = lefthand::Equipped(actor, kLeftIndex);
    const auto* gun = Data(right);
    if (!Charged(left) || !gun || Data(left)->ammo != gun->ammo) return;
    const auto keepRight = index == kRightIndex ? remaining : before;
    const auto keepLeft = Magazine(actor, kLeftIndex);
    if (!keepRight && !keepLeft) return;
    actor.ReloadWeapon({ right.object->As<RE::TESObjectWEAP>(), right.instanceData.get() }, RE::BGSEquipIndex{ kRightIndex });
    const auto charge = Magazine(actor, kRightIndex);
    const auto loaded = std::min(charge, keepRight);
    actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kRightIndex }, loaded);
    actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kLeftIndex }, std::min(charge - loaded, keepLeft));
    if (loaded && firingBeforeCoreShot && gun->flags.any(RE::WEAPON_FLAGS::kAutomatic)) interruptedBurst = right.object;
}

// A stack that is not the right hand's only copy: a second weapon like the right one, else the strongest pistol.
lefthand::Pick FindLeftPistol(RE::Actor& actor, const RE::TESForm* right)
{
    lefthand::Pick best;
    std::uint16_t damage{};
    auto* list = actor.inventoryList;
    if (!list) return best;
    RE::BSAutoLock<RE::BSReadWriteLock, RE::BSAutoLockReadLockPolicy> guard(list->rwLock);
    for (const auto& item : list->data) {
        std::uint32_t stackID = 0;
        for (auto* stack = item.stackData.get(); stack; stack = stack->nextStack.get(), ++stackID) {
            if (stack->IsEquipped() && stack->GetCount() < 2) continue;
            const auto* extra = stack->extra ? stack->extra->GetByType<RE::ExtraInstanceData>() : nullptr;
            const auto* instance = extra ? extra->data.get() : nullptr;
            if (item.object == right) return { item.object, stackID };
            if (!Pistol(item.object, instance)) continue;
            const auto* data = instance ? static_cast<const RE::TESObjectWEAP::InstanceData*>(instance) : &item.object->As<RE::TESObjectWEAP>()->weaponData;
            if (!best.object || data->attackDamage > damage) best = { item.object, stackID }, damage = data->attackDamage;
        }
    }
    return best;
}

// Why the left hand will not take `item` beside the right hand's weapon; empty when it will. With Northern Fables
// loaded its offhand rule has a one-handed melee weapon beside a right-hand one (its sword dual wield, on its graph
// states); every other pair is ours (a Power Fist, and a sword beside a gun, went in neither hand).
std::string_view LeftRefusal(const RE::TESForm* item, bool needsRight = true)
{
    static const bool fables = GetModuleHandleW(L"B21_NorthernFables.dll") != nullptr;
    auto* object = item ? const_cast<RE::TESForm*>(item)->As<RE::TESBoundObject>() : nullptr;
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!enabled || !player) return "dual wielding is off";
    if (!object || !Pairs({ object, nullptr })) return "the item is not a weapon the left hand takes";
    const auto right = lefthand::Equipped(*player, kRightIndex);
    if (fables && KindOf({ object, nullptr }) == grips::Kind::kMelee1H && KindOf(right) == grips::Kind::kMelee1H)
        return "Northern Fables dual wields two one-handed melee weapons";
    if (needsRight && !Pairs(right)) return "the right hand holds no weapon";
    return {};
}

// FusionFramework's offhand rule: the weapons this mod's left hand takes, whatever the right hand holds now.
bool TakesOffhand(RE::Actor&, const RE::TESForm* item)
{
    return LeftRefusal(item, false).empty();
}

// The left-hand key's rule (FusionFramework owns the key and the offhand designation): the offhand weapon beside the
// right hand's.
lefthand::Pick PickLeft(RE::Actor& player)
{
    const auto* item = lefthand::Offhand();
    if (!LeftRefusal(item).empty()) return {};
    auto* object = const_cast<RE::TESForm*>(item)->As<RE::TESBoundObject>();
    const auto stack = lefthand::FreeStack(player, object);
    if (!stack) return {};
    // Before the equip, which asks for the body's weapon animations (WeaponKeywords); Update clears a refused one.
    if (!Gun({ object, nullptr })) ourMelee = object;
    return { object, *stack };
}

// The equip loads a full magazine without asking what the right gun already holds.
void LeftEquipped(RE::Actor& actor, const lefthand::Pick& pick)
{
    LoadLeft(actor);
    if (!IsPlayer(actor)) return;
    const auto left = lefthand::Equipped(actor, kLeftIndex);
    ourMelee = Gun(left) ? nullptr : pick.object;
    // Update is not there to remember it in the Pip-Boy, where the right weapon can be changed next.
    kept = { pick.object, Magazine(actor, kLeftIndex), left.instanceData };
}

// The engine's own graph-event handlers for a weapon event; they take the equip index as the payload.
void LeftWeaponEvent(RE::Actor& actor, const char* tag)
{
    const RE::BSAnimationGraphEvent event{ 0, RE::BSFixedString(tag), RE::BSFixedString("1") };
    static_cast<RE::BSTEventSink<RE::BSAnimationGraphEvent>&>(actor).ProcessEvent(event, nullptr);
}

using Fire = void (*)(const RE::BGSObjectInstance&, RE::TESObjectREFR*, RE::BGSEquipIndex, RE::TESAmmo*, RE::AlchemyItem*);

// `heldSeconds`: a hold-to-power gun's charge. CombatFormulas::CalcWeaponPower (from Projectile::Launch) takes a
// player's shot power from the attack handler's right attack hold whatever hand fires, so it stands in for the shot.
void FireLeft(RE::Actor& actor, const RE::BGSObjectInstance& left, float heldSeconds = -1)
{
    static REL::Relocation<Fire> fire{ RE::ID::TESObjectWEAP::Fire };
    // PlayerCharacter::UseAmmo starts the player's reload, the right gun's, when any hand's magazine runs dry: beside
    // the left gun's own reload it lowered and reloaded a full right gun (in game).
    auto* player = IsPlayer(actor) && shadow::Loaded(actor.GetFormID()) ? RE::PlayerCharacter::GetSingleton() : nullptr;
    const bool autoReload = player && player->autoReload;
    if (player) player->autoReload = false;
    auto* controls = heldSeconds >= 0 && IsPlayer(actor) ? RE::PlayerControls::GetSingleton() : nullptr;
    auto* attack = controls ? controls->attackHandler : nullptr;
    const float rightHeld[2]{ attack ? attack->rightAttackHeldSeconds : 0, attack ? attack->rightAttackLastHeldSeconds : 0 };
    if (attack) attack->rightAttackHeldSeconds = attack->rightAttackLastHeldSeconds = heldSeconds;
    // B21_CND reads the firing hand to wear the left gun, not its twin in the right hand.
    lefthand::SetFiringIndex(kLeftIndex);
    fire(left, &actor, RE::BGSEquipIndex{ kLeftIndex }, nullptr, nullptr);
    lefthand::SetFiringIndex(kRightIndex);
    if (attack) attack->rightAttackHeldSeconds = rightHeld[0], attack->rightAttackLastHeldSeconds = rightHeld[1];
    if (player) player->autoReload = autoReload;
    pose::Kick(actor, left, grips::Name(KindOf(left)));
}

std::uintptr_t (*originalQueueAction)(const std::byte*){};
float (*originalWeaponAP)(RE::BGSObjectInstance, bool, bool){};
Fire originalFire{};
bool (*originalPerformAction)(RE::Actor*, RE::BGSAction*, RE::TESObjectREFR*){};
RE::BSEventNotifyControl (*originalVatsFired)(RE::VATS*, const RE::WeaponFiredEvent&, RE::BSTEventSource<RE::WeaponFiredEvent>*){};
thread_local std::uint32_t queuedAttacks{};
thread_local bool firingLeftVats{};

std::uintptr_t QueueAction(const std::byte* menu)
{
    // Read the live count so undoing a selection also frees the left rounds it reserved.
    queuedAttacks = *reinterpret_cast<const std::uint32_t*>(menu + ids::kQueuedVatsActions);
    return originalQueueAction(menu);
}

std::uint32_t VatsRounds(const RE::BGSObjectInstance& weapon)
{
    static REL::Relocation<std::uint32_t (*)(RE::BGSObjectInstance)> rounds{ ids::VatsRounds };
    return rounds(weapon);
}

float WeaponAP(RE::BGSObjectInstance weapon, bool vats, bool power)
{
    const auto right = originalWeaponAP(weapon, vats, power);
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!vats || !player || !Gun(weapon) || weapon.object != lefthand::Equipped(*player, kRightIndex).object) return right;
    const auto left = lefthand::Equipped(*player, kLeftIndex);
    if (!Gun(left)) return right;

    // QueueAction applies perks and splits this price across the right gun's burst, including any reload.
    const auto burst = Data(left)->flags.any(RE::WEAPON_FLAGS::kAutomatic) ? VatsRounds(weapon) : 1U;
    const auto cost = VatsCost(right, originalWeaponAP(left, vats, power), burst, Magazine(*player, kLeftIndex), queuedAttacks);
    Click("vats: queued {} right {:.2f} paired {:.2f} left burst {}", queuedAttacks, right, cost, burst);
    return cost;
}

RE::BSEventNotifyControl VatsFired(RE::VATS* vats, const RE::WeaponFiredEvent& event, RE::BSTEventSource<RE::WeaponFiredEvent>* source)
{
    // The right projectile owns command progress, camera tracking and critical charge.
    if (firingLeftVats) return RE::BSEventNotifyControl::kContinue;
    return originalVatsFired(vats, event, source);
}

bool PerformAction(RE::Actor* actor, RE::BGSAction* action, RE::TESObjectREFR* target)
{
    // UseAmmo cycles a bolt-action gun on the actor's main graph. A left .44 would cancel the right burst.
    if (firingLeftVats && actor == RE::PlayerCharacter::GetSingleton()) {
        static REL::Relocation<RE::TESForm* (*)(RE::DEFAULT_OBJECT)> getDefault{ ids::GetDefaultObject };
        if (action == getDefault(RE::DEFAULT_OBJECT::kActionBoltCharge)) return false;
    }
    return originalPerformAction(actor, action, target);
}

RE::BSTSmartPointer<RE::VATSCommand> PlayerVatsShot(RE::TESObjectREFR* shooter, RE::BGSEquipIndex index)
{
    if (index.index != kRightIndex || shooter != RE::PlayerCharacter::GetSingleton()) return {};
    auto* vats = RE::VATS::GetSingleton();
    if (!vats || vats->mode.get() != RE::VATS::VATS_MODE_ENUM::kPlayback || vats->VATSAttacker.get() != shooter) return {};
    RE::BSAutoLock guard(vats->spinLock);
    if (vats->commands.empty()) return {};
    const auto& command = vats->commands.front();
    if (!command || command->action != RE::ActionPoints::Action::kRanged || command->flags1.stranger || !command->fireShots) return {};
    return command;
}

void FireWeapon(const RE::BGSObjectInstance& weapon, RE::TESObjectREFR* shooter, RE::BGSEquipIndex index, RE::TESAmmo* ammo, RE::AlchemyItem* poison)
{
    const auto command = PlayerVatsShot(shooter, index);
    const std::uint8_t before = command ? command->fireShots : 0;
    const bool first = command && !command->flags2.shotFired;
    originalFire(weapon, shooter, index, ammo, poison);
    // Only a real shot spends a round from the command. Wait for the right gun's event dispatch to finish.
    if (!command || !Gun(weapon)) return;
    auto& player = *RE::PlayerCharacter::GetSingleton();
    const auto it = wielders.find(player.GetFormID());
    if (it == wielders.end()) return;
    auto& wielder = it->second;
    const auto left = lefthand::Equipped(player, kLeftIndex);
    if (!Gun(left) || !Magazine(player, kLeftIndex)) return;
    const auto* data = Data(left);
    const bool automatic = data->flags.any(RE::WEAPON_FLAGS::kAutomatic);
    if (!wielder.vatsBurst.LeftShot(before, command->fireShots, first, automatic, VatsRounds(weapon))) return;
    firingLeftVats = true;
    FireLeft(player, left, data->flags.any(RE::WEAPON_FLAGS::kHoldInputToPower) ? data->fullPowerSeconds : -1.0F);
    firingLeftVats = false;
    Click("vats: paired shot, cost {:.2f}, burst remaining {}, left magazine {}", command->actionPointCost, command->fireShots, Magazine(player, kLeftIndex));
    if (first) shadow::Fire(player, automatic ? "attackStartAuto" : "attackStart");
    wielder.sinceShot = 0;
    wielder.shotInterval = ShotInterval(data->attackDelaySec, data->speed, automatic, settings.semiAutoSeconds);
    wielder.release = "attackRelease";
}

using ModifyMovement = void (*)(RE::PlayerCharacter*, float, RE::NiPoint3&, RE::NiPoint3&);
ModifyMovement originalModifyMovement{};

// Each shot grows only its own hand's cone of fire (AimModel::ApplyShotRecoil), and the crosshair shows the right hand's
// alone. Two guns bloom one cone: a shot also grows the other hand's by the firing weapon's own increase per shot; each
// cone shrinks at its own weapon's rate.
void ShareBloom(RE::AimModel* const (&models)[2])
{
    static RE::AimModel* seen[2]{};
    static std::uint32_t counted[2]{};
    float grow[2]{};
    for (std::size_t hand = 0; hand < 2; ++hand) {
        const auto shots = models[hand] ? models[hand]->continuousShots : 0;
        if (models[hand] && models[hand] == seen[hand] && models[1 - hand])
            grow[1 - hand] = static_cast<float>(NewShots(counted[hand], shots)) * models[hand]->aimModelData.aimModelConeIncreasePerShot;
        seen[hand] = models[hand];
        counted[hand] = shots;
    }
    for (std::size_t hand = 0; hand < 2; ++hand)
        if (grow[hand] > 0) models[hand]->fireConeSize = std::min(1.0F, models[hand]->fireConeSize + grow[hand]);
}

// Every shot adds recoil to its own hand's aim model, but the engine turns the player's view by the right hand's alone.
void LeftRecoil(RE::PlayerCharacter* player, float delta, RE::NiPoint3& move, RE::NiPoint3& turn)
{
    static REL::Relocation<void (*)(RE::AimModel*, RE::NiPoint2&)> applyAimAdjust{ ids::ApplyAimAdjust };
    if (auto* data = player->currentProcess ? player->currentProcess->middleHigh : nullptr) {
        RE::AimModel* models[2]{};
        RE::BSAutoLock guard(data->equippedItemsLock);
        for (auto& item : data->equippedItems) {
            const auto index = item.equipIndex.index;
            if (index > kLeftIndex || !item.data || !item.item.object || !item.item.object->Is(RE::ENUM_FORM_ID::kWEAP)) continue;
            models[index] = static_cast<RE::EquippedWeaponData*>(item.data.get())->aimModel;
            if (auto* model = models[index]; model && index == kLeftIndex) {
                RE::NiPoint2 recoil{};
                applyAimAdjust(model, recoil);
                turn.x += recoil.y;
                turn.z += recoil.x;
            }
        }
        ShareBloom(models);
    }
    originalModifyMovement(player, delta, move, turn);
}

// The left gun's fire state ends (LeftFireEnds). Fire's PlayFireSounds starts an automatic gun's looping attack sound on
// the hand's EquippedWeaponData, and the engine stops it only when that hand's attack state leaves its automatic fire
// (Actor::SetAttackState), which the left hand never goes through: the loop played on after the left trigger was let go.
// An unequip destroys the data, which stops it too.
void EndLeftFire(RE::Actor& actor, std::string_view release)
{
    static REL::Relocation<void (*)(RE::EquippedWeaponData*)> stop{ ids::StopLoopingFireSounds };
    shadow::StopFire(actor, release);
    auto* data = actor.currentProcess ? actor.currentProcess->middleHigh : nullptr;
    if (!data) return;
    RE::BSAutoLock guard(data->equippedItemsLock);
    for (auto& item : data->equippedItems)
        if (item.equipIndex.index == kLeftIndex && item.data && item.item.object && item.item.object->Is(RE::ENUM_FORM_ID::kWEAP))
            stop(static_cast<RE::EquippedWeaponData*>(item.data.get()));
}

bool Holds(const RE::NiAVObject* root, const RE::NiAVObject* node)
{
    if (!root || root == node) return root;
    const auto* parent = const_cast<RE::NiAVObject*>(root)->IsNode();
    return parent && std::ranges::any_of(parent->children, [node](const auto& child) { return Holds(child.get(), node); });
}

// From a hand's weapon bone to where its gun's shots leave it; 0 without one.
float BarrelLength(RE::Actor& actor, std::uint32_t hand)
{
    auto* data = actor.currentProcess ? actor.currentProcess->middleHigh : nullptr;
    if (!data) return 0;
    RE::BSAutoLock guard(data->equippedItemsLock);
    for (const auto& item : data->equippedItems) {
        if (item.equipIndex.index != hand || !item.data || !item.item.object || !item.item.object->Is(RE::ENUM_FORM_ID::kWEAP)) continue;
        const auto* muzzle = static_cast<const RE::EquippedWeaponData*>(item.data.get())->fireNode;
        // The engine keeps no reference on the node: one left from a weapon's removed 3D is freed memory (a player's crash).
        if (!muzzle || (!Holds(actor.Get3D(false), muzzle) && !(IsPlayer(actor) && Holds(actor.Get3D(true), muzzle)))) return 0;
        const RE::NiAVObject* grip = muzzle;
        while (grip && grip->name != (hand == kLeftIndex ? "WeaponLeft" : "Weapon")) grip = grip->parent;
        return grip ? muzzle->world.translate.GetDistance(grip->world.translate) : 0;
    }
    return 0;
}

// The player's engine reload of the right gun. The engine refuses a full magazine, so a full right gun gives up one
// round's place first, and gets it back should the reload be refused anyway.
bool RightReload(RE::Actor& actor, const RE::TESObjectWEAP::InstanceData& right)
{
    const auto rounds = Magazine(actor, kRightIndex);
    if (right.ammoCapacity > 1 && rounds >= right.ammoCapacity)
        actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kRightIndex }, right.ammoCapacity - 1U);
    if (RE::PlayerControls::GetSingleton()->DoAction(RE::DEFAULT_OBJECT::kActionReload, RE::ActionInput::ACTIONPRIORITY::kTry)) return true;
    actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kRightIndex }, rounds);
    return false;
}

// Without the left gun's own animation (no shadow): the engine's own reload, the right gun's animation, sound and
// perks, and no shooting meanwhile. It refuses a full magazine, so a full right gun gives up one round's place first. The round itself stays in the inventory: nothing is
// lost when the reload is interrupted.
// Beside a right hand with no reload to give (a melee weapon, a full one-round launcher) the left gun goes down for
// kOwnReloadSeconds and comes back loaded.
void StartReload(RE::Actor& actor, Wielder& wielder)
{
    const auto* right = Data(lefthand::Equipped(actor, kRightIndex));
    if (!right || Refill(actor, kLeftIndex) <= Magazine(actor, kLeftIndex)) return;
    const bool full = Magazine(actor, kRightIndex) >= right->ammoCapacity;
    if (right->type.get() != RE::WEAPON_TYPE::kGun || !right->ammo || (full && right->ammoCapacity <= 1)) {
        wielder.reload = kOwnReloadSeconds * settings.reloadPenalty;
        return;
    }
    if (!IsPlayer(actor)) return;
    bothReloadAsked = 1.0F;
    if (RightReload(actor, *right)) return;
    bothReloadAsked = 0;
    wielder.reload = kOwnReloadSeconds * settings.reloadPenalty;
}

// The next right reload loads both guns at once: only when both need one. The engine starts the right gun's, so the shadow
// has to know before its reloadStart.
bool ReloadTogether(RE::Actor& actor)
{
    const bool together = actor.gunState != RE::GUN_STATE::kReloading &&
                          ReloadsTogether(Magazine(actor, kLeftIndex), Refill(actor, kLeftIndex), Magazine(actor, kRightIndex), Refill(actor, kRightIndex), trigger.reload || bothReloadAsked > 0);
    shadow::ReloadTogether(actor.GetFormID(), together);
    return together;
}

// A reload both hands authored, asked for by the left gun: the engine's reload of the right gun. Its reloadStart starts the left clip on the same frame.
// False: the engine refused it, and the left gun reloads on its own.
bool PairedReload(RE::Actor& actor)
{
    const auto* right = Data(lefthand::Equipped(actor, kRightIndex));
    if (!right || right->type.get() != RE::WEAPON_TYPE::kGun) return false;
    const bool started = RightReload(actor, *right);
    Click("click: paired reload: both guns{}", started ? "" : " refused; left gun alone");
    return started;
}

// Third person: the weapons are up, not hanging in the relaxed stance. A right-hand gun says when (the engine relaxes
// and raises it); a melee weapon has no relaxed stance, so beside one the left gun's own shots do.
bool Raised(RE::Actor& actor, const Wielder& wielder)
{
    // A left shot leaves the engine's gun state relaxed: without its own alert every held automatic shot went through
    // the raise first and fired like a semi-automatic.
    return wielder.alert > 0 || (Gun(lefthand::Equipped(actor, kRightIndex)) && actor.gunState != RE::GUN_STATE::kRelaxed);
}

bool PairedPress(RE::Actor& player);

// The attack buttons as pressed, before AttackEvent sends them to a hand: slot 0 PrimaryAttack, 1 SecondaryAttack.
struct Buttons {
    bool held[2]{};
    float seconds[2]{};
    bool Both() const { return held[0] && held[1]; }
};
Buttons attackButtons;

// The hands guard (both buttons held, Guards, or the block key held) with the game's own block. A right melee weapon
// blocks as the block button would have it (ActionLeftAttack; ActionLeftRelease lowers it), and a left melee weapon's
// shadow follows from the actor's graph events. Beside a right gun the left melee weapon blocks alone, on its shadow,
// with the actor's IsBlocking, which the engine's hits read for the block's damage, perks, recoil and AP.
enum class Guarder { kNone, kRight, kLeft };
struct Guard {
    bool key{};        // the block key is held
    bool wanted{};
    bool raised{};     // the block is up
    Guarder by{};
    bool rightSpent{}; // the right button guarded: no power attack until it is let go
};
Guard guarding;

Guarder GuarderOf(RE::Actor& player)
{
    const auto melee = [&](std::uint32_t index) {
        const auto* data = Data(lefthand::Equipped(player, index));
        return data && data->type.get() != RE::WEAPON_TYPE::kGun;
    };
    return melee(kRightIndex) ? Guarder::kRight : melee(kLeftIndex) ? Guarder::kLeft : Guarder::kNone;
}

void PlayerTrigger(RE::Actor& actor, Wielder& wielder, const RE::BGSObjectInstance& left, float seconds)
{
    // The hands guard beside a right melee weapon: the left gun holds its fire, and the hold that guarded fires no more.
    if (guarding.raised || trigger.guarded) {
        trigger.pressed = false;
        if (wielder.sinceShot >= 0) {
            EndLeftFire(actor, wielder.release);
            wielder.sinceShot = -1;
            wielder.autoFire = false;
        }
        return;
    }
    const auto* data = Data(left);
    const bool automatic = data->flags.any(RE::WEAPON_FLAGS::kAutomatic);
    const bool reload = std::exchange(trigger.reload, false);
    bool fire = automatic ? trigger.held : trigger.pressed;
    // A hold-to-power gun (Gauss rifle) charges while its trigger is held and fires when it is let go. It fired at the
    // press with the right trigger's hold as its power.
    const bool holdToPower = !automatic && data->flags.any(RE::WEAPON_FLAGS::kHoldInputToPower);
    if (holdToPower && wielder.charge >= 0) {
        if (trigger.held) {
            wielder.charge += seconds;
            trigger.pressed = false;
            return;
        }
        fire = true;
    }
    // A charging-attack gun (minigun) on its own animation fires its first shot after the spin-up, not at the press: its
    // graph spins up on attackStartAutoCharge before its first WeaponFire.
    const bool charging = automatic && data->flags.any(RE::WEAPON_FLAGS::kChargingAttack);
    const bool spinsUp = charging && shadow::Loaded(actor.GetFormID());
    const auto events = FireEventsOf(automatic, charging, holdToPower);
    const float interval = ShotInterval(data->attackDelaySec, data->speed, automatic, settings.semiAutoSeconds);
    // A fire both hands authored (semi-automatic guns): either trigger is the right hand's attack (AttackEvent sends the
    // left press there), which starts the fire on both graphs; each gun fires on its own clip's WeaponFire.
    // shortcut: automatics and charging guns keep their own triggers; pair their loops if an author asks.
    if (PairedPress(actor)) {
        for (auto shots = shadow::Shots(actor.GetFormID()); shots && Magazine(actor, kLeftIndex); --shots) {
            FireLeft(actor, left);
            wielder.alert = kAlertSeconds;
        }
        trigger.pressed = false;  // only Papyrus' PullTrigger gets here; DoAction cannot start a gun's attack
        if (!reload) return;
    }
    // A held automatic on its own animation fires at the rate its looping fire plays (attackStartAuto; Update ends it
    // with attackRelease). The attack delay is the semi-automatic rate: a 30-round rifle fired 0.27 s apart and read as
    // single shots.
    if (wielder.autoFire && fire && actor.weaponState == RE::WEAPON_STATE::kDrawn && Magazine(actor, kLeftIndex)) {
        auto shots = AutoShots(shadow::Shots(actor.GetFormID()), wielder.cooldown <= 0, wielder.loop);
        // Spinning up: no shot yet, and the fire stays on (LeftFireEnds would end it 1.5 intervals after the press).
        if (!shots && !wielder.loop.looping && spinsUp) wielder.sinceShot = 0;
        if (shots && !wielder.loop.looping) wielder.cooldown = interval;
        for (; shots && Magazine(actor, kLeftIndex); --shots) {
            FireLeft(actor, left);
            wielder.sinceShot = 0;
            wielder.alert = kAlertSeconds;
        }
        return;
    }
    if (wielder.cooldown > 0 || actor.weaponState != RE::WEAPON_STATE::kDrawn) {
        if (trigger.pressed && !std::exchange(trigger.waited, true))
            Click("click: left gun waits (cooldown {:.2f}, weapon state {})", wielder.cooldown, std::to_underlying(actor.weaponState));
        return;
    }
    trigger.pressed = trigger.waited = false;
    if (fire || reload)
        Click("click: left gun {} (magazine {})",
            reload || !Magazine(actor, kLeftIndex) ? "reloads" : wielder.raising || Raised(actor, wielder) ? "fires" : "comes up first", Magazine(actor, kLeftIndex));
    if (reload) {
        // The reload key loads both guns. With the left gun's own animation Update takes the key first.
        StartReload(actor, wielder);
        // The reload state takes a few frames to show; until then the trigger would ask again every tick.
        wielder.cooldown = 0.5F;
    } else if (fire && !Magazine(actor, kLeftIndex)) {
        // An empty left gun reloads alone; the right one keeps firing.
        if (Refill(actor, kLeftIndex) > 0) wielder.reload = kOwnReloadSeconds * settings.reloadPenalty;
        wielder.cooldown = 0.5F;
    } else if (fire && !wielder.raising && !Raised(actor, wielder)) {
        // Out of combat the third-person stance lets the guns hang; the right trigger's animation brings them up, the
        // left trigger has none. ActionGunReady does it (in game); the shot follows.
        RE::PlayerControls::GetSingleton()->DoAction(RE::DEFAULT_OBJECT::kActionGunReady, RE::ActionInput::ACTIONPRIORITY::kTry);
        wielder.raising = trigger.pressed = true;
        wielder.cooldown = settings.raiseSeconds;
        wielder.alert = kAlertSeconds;
    } else if (fire && holdToPower && wielder.charge < 0) {
        wielder.raising = false;
        wielder.alert = kAlertSeconds;
        wielder.charge = 0;
        shadow::Fire(actor, events.start);
    } else if (fire && holdToPower) {
        // The let-go is the shot; its graph plays it on the release event. No fire state stays on after it.
        wielder.alert = kAlertSeconds;
        FireLeft(actor, left, std::exchange(wielder.charge, -1.0F));
        wielder.cooldown = wielder.shotInterval = interval;
        shadow::Fire(actor, events.release);
    } else if (fire) {
        wielder.raising = false;
        wielder.alert = kAlertSeconds;
        if (!spinsUp) FireLeft(actor, left);
        wielder.cooldown = wielder.shotInterval = interval;
        if (spinsUp) wielder.cooldown = kSpinUpSeconds;
        wielder.sinceShot = 0;
        wielder.autoFire = automatic && shadow::Loaded(actor.GetFormID());
        wielder.loop = { .skip = wielder.autoFire && !spinsUp };
        wielder.release = events.release;
        shadow::Shots(actor.GetFormID());
        shadow::Fire(actor, events.start);
    }
}

// The engine's weaponSwing handler has that hand attacking until the actor's own graph sends attackStop, which a left swing
// never makes it do: an actor with an attacking hand cannot sprint. The engine's attackStop handler would also drop the
// right hand's attack data.
void EndLeftSwing(RE::Actor& player, bool drawn)
{
    if (!leftSwung) return;
    const auto found = wielders.find(player.GetFormID());
    if (drawn && found != wielders.end() && (found->second.strike > 0 || found->second.cooldown > 0 || shadow::Swinging(player.GetFormID()))) return;
    static REL::Relocation<bool (*)(RE::Actor*, std::uint32_t, RE::ATTACK_STATE_ENUM)> setAttackState{ ids::SetAttackState };
    setAttackState(&player, kLeftIndex, RE::ATTACK_STATE_ENUM::kNone);
    leftSwung = false;
}

// The engine's power attack delays, the ones AttackBlockHandler times a held attack button by.
float PowerDelay(bool first)
{
    static auto* initial = RE::GetINISetting("fInitialPowerAttackDelay:Controls");
    static auto* subsequent = RE::GetINISetting("fSubsequentPowerAttackDelay:Controls");
    const auto* setting = first ? initial : subsequent;
    return setting ? setting->GetFloat() : 0.4F;
}

// Game thread, every tick for the player.
void RaiseGuard(RE::Actor& player, bool up)
{
    const auto by = up && !guarding.raised ? GuarderOf(player) : guarding.by;
    // Two guns: nothing to block with.
    up = up && by != Guarder::kNone;
    guarding.wanted = up;
    if (up) {
        trigger.guarded = true;
        if (attackButtons.held[0] || attackButtons.held[1]) guarding.rightSpent = true;
    }
    // The graph ends the left block as it ends the engine's own, once the raise has played: the actor's block ends with
    // it (the engine's IsBlocking goes false the same way), and nothing is raised again until the buttons are let go.
    if (guarding.raised && guarding.by == Guarder::kLeft && shadow::TakeBlockOver(player.GetFormID())) player.SetGraphVariableBool("IsBlocking", false);
    if (up == guarding.raised) return;
    auto* controls = RE::PlayerControls::GetSingleton();
    guarding.by = by;
    using enum RE::DEFAULT_OBJECT;
    if (guarding.by == Guarder::kRight) {
        // Mid-swing the graph takes the block from its attack states; refused, it is asked again next tick.
        if (!controls->DoAction(up ? kActionLeftAttack : kActionLeftRelease, RE::ActionInput::ACTIONPRIORITY::kTry) && up) return;
    } else {
        // The right gun stops firing as on its button's release.
        if (up) controls->DoAction(kActionRightRelease, RE::ActionInput::ACTIONPRIORITY::kTry), shadow::TakeBlockOver(player.GetFormID());
        shadow::Fire(player, up ? "blockStart" : "blockStop");
        player.SetGraphVariableBool("IsBlocking", up);
        player.wantBlocking = up;
    }
    guarding.raised = up;
    Click("click: hands guard {} ({} hand)", up ? "up" : "down", guarding.by == Guarder::kRight ? "right" : "left");
}

// What the engine's own melee attack action sets up (ActorStateManager::SetStatesAfterAction): the race's attack data for
// that idle event in the actor's process, where the hit handler takes the hit's damage, stagger and power attack flag
// and the swing handler its sounds and grunt; and that hand's attack.
void StartLeftAttack(RE::Actor& actor, const char* event)
{
    using Find = bool (*)(RE::AIProcess*, RE::Actor*, const RE::BSFixedString&, RE::NiPointer<RE::BGSAttackData>&);
    using Start = void (*)(RE::Actor*, RE::BGSEquipIndex, const RE::NiPointer<RE::BGSAttackData>&);
    static REL::Relocation<Find> find{ ids::FindAttackData };
    static REL::Relocation<Start> start{ ids::StartMeleeAttack };
    RE::NiPointer<RE::BGSAttackData> data;
    const bool found = actor.currentProcess && find(actor.currentProcess, &actor, RE::BSFixedString(event), data) && data;
    if (found) start(&actor, RE::BGSEquipIndex{ kLeftIndex }, data);
    Click("click: left attack data for {}: {}", event, found ? "found" : "none");
    leftSwung = true;
}

// A melee weapon in the left hand: the arm swings (Pose.cpp) and the engine's own swing and hit handlers do the rest.
// A press swings; held on, it power attacks on the engine's delays (PowerAttackDue), unless both buttons are held.
void PlayerSwing(RE::Actor& actor, Wielder& wielder, float seconds)
{
    trigger.reload = false;
    if (wielder.strike > 0 && (wielder.strike -= seconds) <= 0) LeftWeaponEvent(actor, "HitFrame");
    // The weapon's own clips ("_l" ones too) swing and hit on their own annotations (the shadow's weaponSwing and HitFrame).
    const auto id = actor.GetFormID();
    const bool authored = shadow::Swings(id) || (shadow::LeftActions(id) & Bit(Action::kMelee));
    const auto strikes = shadow::TakeStrikes(id);
    for (std::uint32_t i = 0; authored && i < strikes.swings; ++i) LeftWeaponEvent(actor, "weaponSwing"), leftSwung = true;
    for (std::uint32_t i = 0; authored && i < strikes.hits; ++i) LeftWeaponEvent(actor, "HitFrame");
    if (guarding.raised || guarding.wanted) {
        trigger.pressed = false;
        return;
    }
    const bool power = trigger.held && !trigger.guarded && !attackButtons.Both() && PowerAttackDue(trigger.heldSeconds, trigger.powers, PowerDelay(true), PowerDelay(false));
    if (!(trigger.pressed || power) || wielder.cooldown > 0 || actor.weaponState != RE::WEAPON_STATE::kDrawn) return;
    // The power attack waits for the swing before it to end: the melee graphs start one only from their ready state.
    if (authored && (power ? shadow::Attacking(id) : shadow::Swinging(id))) return;
    trigger.pressed = false;
    if (power) {
        ++trigger.powers;
        // As the engine refuses a power attack while the last one cools down (ActorStateManager::TestInterpretedAction).
        if (actor.IsPowerAttackCoolingDown()) {
            static REL::Relocation<void (*)(const RE::ActorValueInfo*)> flash{ ids::FlashMeter };
            if (IsPlayer(actor)) flash(RE::ActorValue::GetSingleton()->actionPoints);
            Click("click: left power attack refused (cooling down)");
            return;
        }
    }
    const char* event = power ? "meleeattackPowerStart" : "meleeattackStart";
    StartLeftAttack(actor, event);
    if (authored) {
        // A paired press went to the right hand (AttackEvent), which starts both clips: here the left clip plays alone.
        Click("click: left melee plays its own clip ({})", event);
        if (power || !PairedPress(actor)) shadow::Fire(actor, event);
        // Until the clip is on and Swinging takes over.
        wielder.cooldown = 0.2F;
        return;
    }
    Click("click: left melee swings{}", power ? " (power attack)" : "");
    pose::Slash(actor);
    LeftWeaponEvent(actor, "weaponSwing");
    wielder.strike = settings.pose.swingSeconds * pose::kSlashHit;
    wielder.cooldown = settings.pose.swingSeconds;
}

bool Companion(const RE::Actor& actor)
{
    return (actor.niFlags.flags & (1U << 26)) != 0;  // Actor::IsPlayerTeammate
}

bool HumanHands(const RE::Actor& actor)
{
    const auto* race = actor.race;
    const auto* slot = race && race->equipSlotArray.size() > kLeftIndex ? race->equipSlotArray[kLeftIndex].equipSlot : nullptr;
    return slot && HoldsPistols(slot->GetFormID(), [&](std::uint32_t keyword) { return race->HasKeywordID(keyword); });
}

bool OurGun(const RE::Actor& actor, const RE::BGSObjectInstance& left)
{
    return OwnsLeftGun(IsPlayer(actor), HumanHands(actor), Gun(left), Pistol(left));
}

// Some NPCs get a copy of the pistol they draw. Never a companion, a named NPC or a settler (the player arms those, and
// a settler would copy any gun handed to them), and never a legendary or quest gun. The copy stays in the inventory.
bool GiveSecondPistol(RE::Actor& actor, RE::TESForm* right)
{
    const auto* npc = actor.GetNPC();
    if (Companion(actor) || !npc || npc->IsUnique() || (settlers && actor.IsInFaction(settlers)) ||
        !CarriesSecondPistol(actor.GetFormID(), settings.secondPistolChance)) return false;
    RE::BSTSmartPointer<RE::ExtraDataList> worn;
    if (auto* list = actor.inventoryList) {
        RE::BSAutoLock<RE::BSReadWriteLock, RE::BSAutoLockReadLockPolicy> guard(list->rwLock);
        for (const auto& item : list->data)
            for (auto* stack = item.object == right ? item.stackData.get() : nullptr; stack; stack = stack->nextStack.get())
                if (stack->IsEquipped()) worn = stack->extra;
    }
    RE::BSTSmartPointer<RE::ExtraDataList> copy;
    if (worn) {
        using enum RE::EXTRA_DATA_TYPE;
        if (worn->GetLegendaryMod() || worn->HasType(kAliasInstanceArray)) return false;
        copy.reset(new RE::ExtraDataList());
        copy->CopyList(worn.get());
        copy->RemoveExtra(kUniqueID);
    }
    actor.AddObjectToContainer(right->As<RE::TESBoundObject>(), copy, 1, nullptr, RE::ITEM_REMOVE_REASON::kNone);
    spdlog::info("npc {:08X} gets a second {:08X}", actor.GetFormID(), right->GetFormID());
    return true;
}

// An NPC that draws a pistol and carries a second one takes it in the left hand.
void NpcEquip(RE::Actor& actor, const RE::BGSObjectInstance& right)
{
    const auto id = actor.GetFormID();
    if (actor.weaponState != RE::WEAPON_STATE::kDrawn || !Pistol(right) || !HumanHands(actor)) {
        tried.erase(id);
        return;
    }
    auto& last = tried[id];
    const bool seen = last.right == right.object;
    // A companion takes a pistol handed over while the gun is out: looked for about once a second.
    if (seen && (!Companion(actor) || tickCount % 60)) return;
    last.right = right.object;
    if (lefthand::Equipped(actor, kLeftIndex).object) return;
    auto pick = FindLeftPistol(actor, right.object);
    if (!pick.object && GiveSecondPistol(actor, right.object)) pick = FindLeftPistol(actor, right.object);
    if (const auto* before = std::exchange(last.left, pick.object); !pick.object || (seen && before == pick.object)) return;
    if (lefthand::Equip(actor, pick.object, pick.stackID)) LeftEquipped(actor, pick);
    // Every equip culls both weapon bones until the graph draws them; a refused one would leave the right gun hidden.
    else lefthand::SyncCull(actor);
}

// NPCs have no left trigger: the left gun answers each right shot half a beat later.
void NpcTrigger(RE::Actor& actor, Wielder& wielder, const RE::BGSObjectInstance& left, const RE::BGSObjectInstance& right, float seconds)
{
    const auto magazine = Magazine(actor, kRightIndex);
    if (const auto* data = Data(right); data && magazine < wielder.rightSeen) {
        wielder.shotInterval = ShotInterval(data->attackDelaySec, data->speed, data->flags.any(RE::WEAPON_FLAGS::kAutomatic), settings.semiAutoSeconds);
        wielder.follow = 0.5F * wielder.shotInterval;
    }
    wielder.rightSeen = magazine;
    if (wielder.follow < 0 || (wielder.follow -= seconds) >= 0) return;
    const auto rounds = Magazine(actor, kLeftIndex);
    if (!rounds) return;
    FireLeft(actor, left);
    shadow::Fire(actor, "attackStart");
    ++wielder.leftShots;
    wielder.sinceShot = 0;
    // An NPC's left shot takes no round (its magazine read 12/12 after 102 shots, in game): counted here, so
    // its left gun runs dry and plays its own reload. Without a shadow the right gun's reload still loads both.
    if (shadow::Loaded(actor.GetFormID()) && Magazine(actor, kLeftIndex) == rounds)
        actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kLeftIndex }, rounds - 1);
}

bool TakeInLeft(RE::Actor& player, RE::TESBoundObject* object, const RE::TBO_InstanceData* instance = nullptr);

void Update(RE::Actor& actor, float seconds)
{
    const auto id = actor.GetFormID();
    const bool player = IsPlayer(actor);
    auto left = lefthand::Equipped(actor, kLeftIndex);
    // Only hands this mod filled, or left 3D behind in: robots and turrets keep their own weapons at index 1.
    if (player || OurGun(actor, left) || (!left.object && HumanHands(actor) && lefthand::Has3D(actor))) {
        lefthand::Maintain(actor);
        left = lefthand::Equipped(actor, kLeftIndex);
    }
    const auto right = lefthand::Equipped(actor, kRightIndex);
    using enum grips::Kind;
    // The player's left hand takes any gun, and any melee weapon this mod put there; an NPC's a pistol.
    const bool gun = OurGun(actor, left);
    if (player && left.object != ourMelee) ourMelee = nullptr;
    const auto leftKind = gun || (player && ourMelee) ? KindOf(left) : kNone;
    const auto rightKind = KindOf(right);
    // Holstered arms swing in step with the legs, each its own way: nothing to pose.
    const bool drawn = actor.weaponState >= RE::WEAPON_STATE::kDrawing;
    const bool engineReload = actor.gunState == RE::GUN_STATE::kReloading;
    if (player) pose::Mark(LeftCasterState(actor));
    if (player) EndLeftSwing(actor, drawn);
    if (player && settings.logInput) {
        static std::int32_t seen[2]{};
        for (const auto hand : { 0U, 1U })
            if (const auto state = CasterState(actor, hand); state != std::exchange(seen[hand], state))
                Click("click: {} hand's spell caster: state {}", hand ? "right" : "left", state);
    }
    if (player) KeepGunLights(static_cast<RE::PlayerCharacter&>(actor));
    if (player) SlowReloads(actor, leftKind != kNone && gun && Gun(right));
    if (leftKind == kNone) {
        shadow::Follow(actor, left, false, false, false);
        if (player && left.object) kept = {};
        if (player && kept.left) {
            const auto fate = LeftWeaponFate(Pairs(right), lefthand::Displaced(actor) || kept.unequipped);
            if (fate == LeftFate::kForget) kept = {};
            // FusionFramework takes the displaced weapon's 3D out first.
            else if (fate == LeftFate::kRestore && !lefthand::Has3D(actor)) {
                const auto back = std::exchange(kept, {});
                if (TakeInLeft(actor, back.left, back.instance.get()) && Gun(lefthand::Equipped(actor, kLeftIndex)))
                    actor.SetCurrentAmmoCount(RE::BGSEquipIndex{ kLeftIndex }, std::min(back.rounds, Magazine(actor, kLeftIndex)));
            }
        }
        // A spell in the player's left hand takes that hand off the right weapon like a second weapon does. No
        // wielder is made: the left trigger stays the engine's, which casts the spell.
        const bool spell = player && Pairs(right) && SpellHand(actor);
        if (wielders.erase(id) || player) pose::Set(actor, spell && drawn, grips::Of(kSpell), grips::Casts());
        if (spell) {
            pose::FreeLeftArm(actor, PipboyUp() || shadow::Activating(actor));
            pose::Lower(actor, engineReload);
            const auto casting = PlayerCasting(actor, seconds);
            if (static pose::Casting shown{}; casting != std::exchange(shown, casting)) Click("click: left arm's cast pose {}", std::to_underlying(casting));
            pose::Cast(actor, casting);
        }
        if (!player) NpcEquip(actor, right);
        return;
    }
    // The left weapon stays only beside a right one: any that may pair for the player, a pistol for an NPC.
    if (player ? !Pairs(right) || !Pairs(left) : !Pistol(right)) {
        // A right hand emptied mid-switch, or holding a weapon that takes both hands: the left weapon goes back in
        // beside the next one that pairs.
        if (player && kept.left) kept.unequipped = true;
        lefthand::Unequip(actor);
        return;
    }
    if (player) kept = { static_cast<RE::TESBoundObject*>(left.object), Magazine(actor, kLeftIndex), left.instanceData };
    const bool shown = drawn && lefthand::Has3D(actor);
    // Two of a kind: the left arm is the right arm's mirror, animation and all. Else the left hand has its own grip.
    const bool mirrored = MirrorsRightArm(leftKind == rightKind, gun);
    pose::Set(actor, shown, mirrored ? nullptr : grips::Of(leftKind));
    // The engine's item use idle: the left hand is that animation's, and the left weapon is out of sight until it ends.
    const bool usingItem = shadow::Activating(actor);
    pose::FreeLeftArm(actor, (player && PipboyUp()) || usingItem);
    static bool playerUsedItem{};
    if (player && usingItem != std::exchange(playerUsedItem, usingItem)) Click("click: item use {}", usingItem ? "frees the left arm" : "over");
    auto& wielder = wielders[id];
    // A left weapon swapped while paused never shows an empty hand: the old one's reload, charge and fire end here.
    if (const void* weapon = left.instanceData ? static_cast<const void*>(left.instanceData.get()) : left.object; weapon != wielder.weapon)
        wielder = { .weapon = weapon, .leftParts = { wielder.leftParts[0], wielder.leftParts[1] } };
    wielder.tick = tickCount;
    OwnLeftParts(actor, wielder.leftParts);
    // After the parts are renamed (the shadow finds them by those names). Kept while the guns are away too: the
    // shadow plays the left gun's own draw with the actor's. A left melee weapon has one for its "_l" clips.
    const auto oneShot = [](const RE::TESObjectWEAP::InstanceData* data) {
        return data && data->type.get() == RE::WEAPON_TYPE::kGun && !data->flags.any(RE::WEAPON_FLAGS::kAutomatic, RE::WEAPON_FLAGS::kHoldInputToPower);
    };
    shadow::Follow(actor, left, true, !Gun(right), oneShot(Data(left)) && oneShot(Data(right)));
    const auto* vats = player && gun ? RE::VATS::GetSingleton() : nullptr;
    const bool playback = vats && vats->mode.get() == RE::VATS::VATS_MODE_ENUM::kPlayback;
    if (!playback) wielder.vatsBurst = {};
    wielder.cooldown = std::max(0.0F, wielder.cooldown - seconds);
    wielder.alert = std::max(0.0F, wielder.alert - seconds);
    if (wielder.sinceShot >= 0) {
        wielder.sinceShot += seconds;
        if (LeftFireEnds((player && !playback && !trigger.held) || !Magazine(actor, kLeftIndex), wielder.sinceShot, wielder.shotInterval)) {
            EndLeftFire(actor, wielder.release);
            wielder.sinceShot = -1;
            wielder.autoFire = false;
        }
    }
    pose::Ready(actor, Raised(actor, wielder));
    pose::Hips(actor, Heavy(right) ? right.object->GetFormID() : 0, gun && Heavy(left) ? left.object->GetFormID() : 0, actor.meleeAttackState != 0);
    pose::Reach(actor, BarrelLength(actor, kRightIndex), BarrelLength(actor, kLeftIndex));

    // The left gun's own animation reloads it on its own arm: the right gun stays up and keeps firing, and its own
    // reload never loads the left gun (a left reload lowered the right gun).
    const bool own = gun && shadow::Loaded(id);
    if (own && !playback) {
        // Kept through a left reload: a pair the left gun asked for may start on the right one a tick later.
        const bool together = player && wielder.reload <= 0 && ReloadTogether(actor);
        const bool key = player && std::exchange(trigger.reload, false);
        // A reload both hands authored is one move: the right hand's reload starts it on both graphs (Shadow.cpp OnEvent).
        const bool paired = together && (shadow::Pairs(id) & Bit(Action::kReload));
        // The right hand started it (its key, its magazine run dry): the left gun loads on its own clip's ReloadComplete.
        if ((shadow::Joined(id) & Bit(Action::kReload)) && wielder.reload <= 0) wielder.reload = kShadowReloadSeconds * settings.reloadPenalty;
        if (shown && LeftReloads(wielder.reload > 0, Magazine(actor, kLeftIndex), Refill(actor, kLeftIndex), key)) {
            wielder.reload = kShadowReloadSeconds * settings.reloadPenalty;
            if (!paired || !PairedReload(actor)) {
                shadow::ReloadTogether(id, false);
                shadow::Reload(actor, settings.reloadPenalty);
            }
        }
    }
    if (gun) {
        if (!own && engineReload && !wielder.reloading) {
            wielder.rightAtReload = Magazine(actor, kRightIndex);
            // NPCs have no reload key: every reload loads both.
            wielder.bothReload = !player || bothReloadAsked > 0;
            if (player) bothReloadAsked = 0;
        }
        // A reload for both guns that loaded the right one loads the left one with what is left.
        if (!own && !engineReload && wielder.reloading && wielder.bothReload && Magazine(actor, kRightIndex) > wielder.rightAtReload)
            LoadLeft(actor);
        if (!playback && wielder.reload > 0 && ((own && shadow::Reloaded(id)) || (wielder.reload -= seconds) <= 0)) {
            LoadLeft(actor);
            wielder.reload = 0;
        }
    } else wielder.reload = 0;
    wielder.reloading = engineReload;
    // The mirrored left arm holds still through the right gun's whole fire animation, not a fixed time from its shot:
    // a rifle's or shotgun's runs on past it and the left arm played its end.
    const bool rightFires = actor.gunState == RE::GUN_STATE::kFire || actor.gunState == RE::GUN_STATE::kFireSighted;
    if (const auto rounds = Magazine(actor, kRightIndex); (std::exchange(wielder.rightRounds, rounds) > rounds || rightFires) && mirrored && !engineReload)
        pose::Steady(actor);
    if (player) bothReloadAsked = std::max(0.0F, bothReloadAsked - seconds);
    // Each gun goes down for its own reload, so one gun running dry during the other's reload still reloads in view
    const bool leftDown = wielder.reload > 0 || (!own && engineReload && wielder.bothReload);
    // An "_l" reload is shown where its author put it.
    const bool leftLowers = leftDown && !(own && (shadow::LeftActions(id) & Bit(Action::kReload)));
    pose::Lower(actor, engineReload || leftLowers, leftLowers && !engineReload, engineReload && !leftLowers, leftLowers);
    if (player && settings.logInput) {
        static std::string last;
        const auto* process = actor.currentProcess ? actor.currentProcess->middleHigh : nullptr;
        auto now = std::format("shown {} engine reload {} own reload {} raised {} weapon state {} gun state {} weapon cull {:#x} | left hidden by: {}", shown,
            engineReload, wielder.reload > 0, Raised(actor, wielder), std::to_underlying(actor.weaponState), std::to_underlying(actor.gunState),
            process ? static_cast<std::uint8_t>(process->weaponCullCounter) : 0, LeftCull(actor));
        if (now != last) Click("click: hands: {}", now), last = std::move(now);
        if (const auto rounds = Magazine(actor, kRightIndex); rounds != std::exchange(wielder.rightSeen, rounds)) Click("click: right magazine now {}", rounds);
        if (trigger.pressed && (!shown || leftDown))
            Click("click: left press dropped (shown {}, engine reload {}, own reload {:.2f})", shown, engineReload, wielder.reload);
    }
    // The right gun's own reload leaves the left one up and firing. A press while the left gun is down or hidden is
    // dropped: kept, it fired the moment the gun came back up (random shots after clicking through a
    // reload). A held automatic trigger still fires once the gun is back.
    if (playback) {
        trigger = {};
        shadow::Shots(id);
    }
    if (!shown || leftDown || playback || usingItem) {
        if (player) trigger.pressed = false;
        wielder.charge = -1;
        shadow::Meter(id, Magazine(actor, kLeftIndex), 0);
        return;
    }
    if (!player) NpcTrigger(actor, wielder, left, right, seconds);
    else if (gun) PlayerTrigger(actor, wielder, left, seconds);
    else PlayerSwing(actor, wielder, seconds);
    if (gun) shadow::Meter(id, Magazine(actor, kLeftIndex), ChargePower(wielder.charge, Data(left)->fullPowerSeconds));
}

// Test aid (Tune 16): seconds left of a hold of the grenade button, and how long it has been down. No test session
// can press that button, so the hold goes to the engine's own handler from here.
float meleeHold{}, meleeHeld{};

void HoldMelee(float seconds)
{
    auto* controls = meleeHold > 0 ? RE::PlayerControls::GetSingleton() : nullptr;
    if (!controls || !controls->meleeThrowHandler) return;
    RE::ButtonEvent event;
    *reinterpret_cast<std::uintptr_t*>(&event) = REL::Relocation<std::uintptr_t>{ RE::VTABLE::ButtonEvent[0] }.address();
    event.device = RE::INPUT_DEVICE::kKeyboard;
    event.eventType = RE::INPUT_EVENT_TYPE::kButton;
    event.strUserEvent = RE::BSFixedString("Melee");
    event.heldDownSecs = meleeHeld;
    meleeHold -= seconds;
    event.value = meleeHold > 0 ? 1.0F : 0.0F;
    meleeHeld = meleeHold > 0 ? meleeHeld + seconds : 0.0F;
    static_cast<RE::BSInputEventUser*>(controls->meleeThrowHandler)->OnButtonEvent(&event);
}

// Test aid (Tune 22, 23): mouse buttons held down at the engine's own mouse device (bit 0 left, bit 1 right) for
// mouseSeconds, the way its raw input sets them, so the click takes the whole way a real one does. 1.11.240 only.
std::uint8_t mouseDown{};
float mouseHold{}, mouseSeconds{ 0.15F };

void HoldMouse(float seconds)
{
    auto* manager = mouseDown && REX::FModule::IsRuntimeAE() ? RE::BSInputDeviceManager::GetSingleton() : nullptr;
    auto* mouse = manager ? manager->devices[std::to_underlying(RE::INPUT_DEVICE::kMouse)] : nullptr;
    if (!mouse) return;
    auto& buttons = *(reinterpret_cast<std::uint8_t*>(mouse) + ids::kMouseButtonsAE);
    mouseHold -= seconds;
    if (mouseHold > 0) buttons |= mouseDown;
    else buttons &= static_cast<std::uint8_t>(~mouseDown), mouseDown = 0;
}

// Test aid (Tune 25, 26): a key held down at the engine's own keyboard device for mouseSeconds, so a menu gets the press
// the way a real one comes. Keys from successive calls follow each other keyGap seconds apart, from a thread of their
// own: the Pip-Boy pauses Papyrus, so a test queues every key before the first one opens it. 1.11.240 only.
float keyGap{ 1.0F };
Clock::time_point keyNext{};

void PressKey(std::uint32_t key)
{
    const auto at = std::max(Clock::now(), keyNext);
    keyNext = at + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float>(keyGap));
    std::thread([key, at] {
        const auto set = [key](std::uint8_t down) {
            F4SE::GetTaskInterface()->AddTask([key, down] {
                auto* manager = REX::FModule::IsRuntimeAE() ? RE::BSInputDeviceManager::GetSingleton() : nullptr;
                if (auto* keyboard = manager ? manager->devices[std::to_underlying(RE::INPUT_DEVICE::kKeyboard)] : nullptr)
                    reinterpret_cast<std::uint8_t*>(keyboard)[ids::kKeyboardKeysAE + key] = down;
            });
        };
        std::this_thread::sleep_until(at);
        set(1);
        std::this_thread::sleep_for(std::chrono::duration<float>(mouseSeconds));
        set(0);
    }).detach();
}

bool PlayerDual();

// Both buttons held past the power attack delay with two weapons (Guards), or the block key held: the hands guard.
void PlayerGuard(RE::Actor& player)
{
    const bool free = player.weaponState == RE::WEAPON_STATE::kDrawn && !PipboyUp() && !shadow::Activating(player);
    const bool both = PlayerDual() && Guards(GuarderOf(player) != Guarder::kNone, attackButtons.held[0], attackButtons.held[1], attackButtons.seconds[0], attackButtons.seconds[1], PowerDelay(true));
    RaiseGuard(player, free && (guarding.key || both));
}

void Tick()
{
    static auto last = Clock::now();
    const auto now = Clock::now();
    const float seconds = std::min(std::chrono::duration<float>(now - last).count(), 0.1F);
    last = now;
    ++tickCount;
    HoldMelee(seconds);
    HoldMouse(seconds);
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (player && player->Get3D() && !player->IsDead(true)) {
        Update(*player, seconds);
        PlayerGuard(*player);
    }
    leftclip::Set(player && player->GetWeaponMagicDrawn() && Gun(lefthand::Equipped(*player, kLeftIndex)) ? static_cast<int>(Magazine(*player, kLeftIndex)) : -1,
        player && Gun(lefthand::Equipped(*player, kRightIndex)));
    if (auto* lists = settings.npcs || settings.companions ? RE::ProcessLists::GetSingleton() : nullptr) {
        for (const auto& handle : lists->highActorHandles) {
            const auto actor = handle.get();
            if (actor && actor.get() != player && (Companion(*actor) ? settings.companions : settings.npcs) && actor->Get3D() && !actor->IsDeleted() && !actor->IsDead(true)) Update(*actor, seconds);
        }
    }
    // Dead, unloaded or gone: the skeleton is no longer theirs to pose.
    std::erase_if(wielders, [](const auto& entry) {
        if (entry.second.tick == tickCount) return false;
        pose::Drop(entry.first);
        shadow::Drop(entry.first);
        return true;
    });
}

bool Playing()
{
    const auto* ui = RE::UI::GetSingleton();
    return ui && !ui->GameIsPaused();
}

using KeywordSets = RE::BSScrapArray<const RE::IKeywordFormBase*>;
void (*originalWeaponKeywords)(const RE::Actor&, KeywordSets&){};

// The engine matches the body's weapon animations against the keywords of the weapons in both hands, and the left one
// can win: a pistol held like the machete or the rifle beside it. The weapon we put in the left hand never decides;
// the body follows the right hand and the left arm is ours.
void WeaponKeywords(const RE::Actor& actor, KeywordSets& sets)
{
    const auto before = sets.size();
    originalWeaponKeywords(actor, sets);
    if (sets.size() < before + 2) return;
    const auto left = lefthand::Equipped(const_cast<RE::Actor&>(actor), kLeftIndex);
    if (!left.object || !left.object->Is(RE::ENUM_FORM_ID::kWEAP) || (!OurGun(actor, left) && left.object != ourMelee)) return;
    // What MiddleHighUtil::AddItemToTargetKeywords added for it: the instance's own keywords, else the weapon's.
    const RE::BGSKeywordForm* form = static_cast<const RE::TESObjectWEAP*>(left.object);
    if (const auto* data = left.instanceData.get())
        if (const auto* own = data->GetKeywordData()) form = own;
    const RE::IKeywordFormBase* theirs = form;
    for (auto at = sets.size(); at-- > before;) {
        if (sets[at] != theirs) continue;
        sets.erase(sets.begin() + at);
        return;
    }
}

using ButtonFn = void (*)(void*, const RE::ButtonEvent*);

bool PlayerDual()
{
    auto* player = RE::PlayerCharacter::GetSingleton();
    return enabled && player && wielders.contains(player->GetFormID());
}

bool PlayerSpellHands()
{
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!enabled || !player) return false;
    const auto right = lefthand::Equipped(*player, kRightIndex);
    // A hand spell sits in its hand's equip index too (in game): only a weapon counts as one.
    return SpellSplitsHands(Data(right) != nullptr, Pairs(right), SpellHand(*player, 0), SpellHand(*player, 1));
}

// A left press that is the right hand's attack: a fire (semi-automatic guns) or melee attack both hands authored.
bool PairedPress(RE::Actor& player)
{
    const auto* left = Data(lefthand::Equipped(player, kLeftIndex));
    if (!left) return false;
    // Shadow masks a fire pair unless both guns fire one shot a press.
    return shadow::Pairs(player.GetFormID()) & Bit(left->type.get() == RE::WEAPON_TYPE::kGun ? Action::kFire : Action::kMelee);
}
// The hand each attack event's press went to (0 PrimaryAttack, 1 SecondaryAttack), kept until its release: a press
// and its release sent two ways would leave the engine's right attack or the left trigger held when the left weapon
// comes or goes in between. Empty: the engine's own way.
std::string_view attackHand[2];

// AttackBlockHandler's button event, before it tells PrimaryAttack (the right hand) from SecondaryAttack (the left).
// While two weapons are held each press goes straight to its hand's handler, a mouse button's by the button (left
// button = left hand, or the other way round with FusionFramework's [Controls] bSwapMouseButtons). The engine's own
// way runs its dual attack rule first whenever neither hand holds a gun: a press waits for the other button, and the
// two together become a DualAttack that no FO4 weapon answers (in game: sledgehammer + machete, both buttons,
// nothing). A hand spell does the same for the mouse buttons only: the engine has the right hand's spell on the left
// button and the left hand's on the right one. After FusionFramework's hand casting (order 0), which renames a mouse
// press by its button for bare hands with a spell, by the same switch.
bool AttackEvent(void* handler, RE::ButtonEvent& buttonEvent)
{
    const auto* event = &buttonEvent;
    const std::string_view own = event->strUserEvent.c_str();
    const auto slot = own == kRightGunEvent ? 0U : own == kLeftGunEvent ? 1U : 2U;
    if (slot >= std::size(attackHand) || event->disabled) return false;
    attackButtons.held[slot] = event->value != 0.0F;
    attackButtons.seconds[slot] = attackButtons.held[slot] ? std::max(event->heldDownSecs, 0.0F) : 0.0F;
    const bool mouse = event->device.get() == RE::INPUT_DEVICE::kMouse;
    // Weapons away: the press is the engine's, which draws them. Routed to the hidden left gun it only waited, and
    // after a right-hand swap the offhand never came out.
    if (event->QJustPressed())
        attackHand[slot] = RE::PlayerCharacter::GetSingleton()->weaponState != RE::WEAPON_STATE::kDrawn ? std::string_view{}
                           : mouse && (PlayerDual() || PlayerSpellHands())                            ? MouseAttack(event->idCode, own, fusionframework::input::MouseButtonsSwapped())
                           : PlayerDual()                                                             ? own
                                                                                                      : std::string_view{};
    // Both hands authored this move: the left press is the right hand's attack, which starts it on both graphs
    // (Shadow.cpp OnEvent). PlayerControls::DoAction(kActionRightAttack) starts no gun attack (false, in game).
    if (event->QJustPressed() && attackHand[slot] == kLeftGunEvent && PairedPress(*RE::PlayerCharacter::GetSingleton())) attackHand[slot] = kRightGunEvent;
    const auto name = attackHand[slot];
    const bool edge = event->QJustPressed() || event->value == 0.0F;
    if (edge)
        Click("click: {} {} {} '{}' -> {} (weapons {}, spell hands {}, casters left {} right {})", mouse ? "mouse button" : "button", event->idCode,
            event->value != 0.0F ? "down" : "up", own, name.empty() ? "the engine" : name == kLeftGunEvent ? "left hand" : "right hand",
            WeaponOrder(*RE::PlayerCharacter::GetSingleton()), PlayerSpellHands(), CasterState(*RE::PlayerCharacter::GetSingleton(), 0),
            CasterState(*RE::PlayerCharacter::GetSingleton(), 1));
    if (!name.empty()) {
        // What the engine does for an event its dual attack rule left alone. Its entry points, so other plugins'
        // hooks on them (ours on the left one) still run.
        static REL::Relocation<ButtonFn> left{ ids::HandleLeftAttack };
        static REL::Relocation<ButtonFn> right{ ids::HandleRightAttack };
        if (event->value == 0.0F) attackHand[slot] = {};
        auto* held = static_cast<RE::AttackBlockHandler*>(handler);
        const bool down = event->value != 0.0F || event->heldDownSecs < 0.0F;
        auto& userEvent = const_cast<RE::BSFixedString&>(event->strUserEvent);
        const auto was = std::exchange(userEvent, RE::BSFixedString(name.data()));
        if (name == kLeftGunEvent) held->leftAttackButtonHeld = down, left(handler, event);
        else {
            held->rightAttackButtonHeld = down;
            if (event->QJustPressed()) guarding.rightSpent = false;
            // A held right melee weapon's power attack (the engine's, on its held events) waits while both buttons are
            // down, which may become a guard (Guards), and never comes once it guarded.
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (down && !event->QJustPressed() && (attackButtons.Both() || guarding.raised || guarding.rightSpent) && GuarderOf(*player) == Guarder::kRight) {
                userEvent = was;
                buttonEvent.handled = RE::InputEvent::HANDLED_RESULT::kStop;
                return true;
            }
            // Removing a spent core sends attackRelease. Only a continuing input for that same gun may restart it.
            const auto* interrupted = interruptedBurst.exchange(nullptr);
            const auto seconds = event->heldDownSecs;
            if (interrupted && event->QHeldDown() && player->gunState == RE::GUN_STATE::kDrawn &&
                lefthand::Equipped(*player, kRightIndex).object == interrupted) buttonEvent.heldDownSecs = 0;
            right(handler, event);
            buttonEvent.heldDownSecs = seconds;
        }
        userEvent = was;
        buttonEvent.handled = RE::InputEvent::HANDLED_RESULT::kStop;
        return true;
    }
    return false;
}

// The engine's right attack after the event: queued and not started = it waits; neither = the action was refused.
void AttackLogged(void* handler, const RE::ButtonEvent& event)
{
    const std::string_view own = event.strUserEvent.c_str();
    const bool edge = event.QJustPressed() || event.value == 0.0F;
    if ((own != kRightGunEvent && own != kLeftGunEvent) || event.disabled || !edge) return;
    if (const auto* state = static_cast<const RE::AttackBlockHandler*>(handler))
        Click("click:   engine: right attack queued {} started {} timer {:.2f} | debounce {} dual {} power {} | casters left {} right {}",
            state->rightAttackQueued, state->rightAttackPrevFrame, state->attackTimer, state->debounce, state->dualAttackStartTime != 0,
            std::to_underlying(state->checkForPowerAttack.get()), CasterState(*RE::PlayerCharacter::GetSingleton(), 0),
            CasterState(*RE::PlayerCharacter::GetSingleton(), 1));
}

// After the framework's and Northern Fables' button handlers (order 0) on each button.
constexpr int kButtonOrder = 100;

// After Northern Fables' mounted crossbow aim (order 0): that one only answers while riding, which pistols never do.
constexpr int kLeftAttackOrder = 100;

// SecondaryAttack (the left mouse button through AttackEvent, a controller's left trigger) is the left gun's trigger:
// no sights while dual wielding.
bool LeftAttack(const RE::ButtonEvent* event)
{
    // A press with the weapons away is the engine's (it draws them), and so is its release: a release kept from the
    // engine leaves it aiming down the sights.
    static bool engine{};
    if (event->QJustPressed()) engine = !PlayerDual() || RE::PlayerCharacter::GetSingleton()->weaponState != RE::WEAPON_STATE::kDrawn;
    if (engine || !PlayerDual()) {
        trigger.held = trigger.pressed = false;
        return false;
    }
    if (event->QJustPressed()) trigger.pressed = true, trigger.waited = false, trigger.powers = 0, trigger.guarded = false;
    trigger.held = event->value != 0.0F;
    trigger.heldSeconds = trigger.held ? std::max(event->heldDownSecs, 0.0F) : 0.0F;
    return true;
}

// ReadyWeaponHandler's button event: a tap reloads. The engine's reload only looks at the right gun, so the tap is
// remembered for the left one.
// MeleeThrowHandler's button event: a tap bashes, a hold throws the grenade, with the left hand. That hand holds a
// weapon: while it does the handler never sees the button held, so the hold never becomes a throw and the release
// still bashes.
// After Northern Fables' grenade shout (order 0), which still sees the real hold. FusionFramework puts the hold back.
bool MeleeThrow(void*, RE::ButtonEvent& event)
{
    if (event.value != 0.0F && PlayerDual()) event.heldDownSecs = 0.0F;
    return false;
}

bool ReadyWeapon(void* handler, RE::ButtonEvent& buttonEvent)
{
    const auto* event = &buttonEvent;
    // A tap not already taken by a hold (the holster).
    const bool tap = event->value == 0.0F && event->heldDownSecs < 0.3F && !static_cast<RE::ReadyWeaponHandler*>(handler)->actionTaken && PlayerDual();
    auto* player = RE::PlayerCharacter::GetSingleton();
    const auto* right = tap ? Data(lefthand::Equipped(*player, kRightIndex)) : nullptr;
    // The engine starts its reload on a full right gun too: the arm went down for a second beside the left gun's own
    // reload (in game). With the left gun's own animation the tap leaves a full right gun be, once drawn: a
    // holstered one the tap draws. shortcut: the tap's rarer uses (play the holotape in view, throw a grabbed object)
    // wait until the right gun has fired; pass them on if anyone misses them.
    if (tap) trigger.reload = true, bothReloadAsked = 1.0F, ReloadTogether(*player);
    return right && right->ammo && player->weaponState == RE::WEAPON_STATE::kDrawn && shadow::Loaded(player->GetFormID()) &&
           Magazine(*player, kRightIndex) >= right->ammoCapacity;
}

Settings ReadSettings()
{
    const auto document = SettingsStore().Load();
    Settings out;
    const auto number = [&](std::string_view table, std::string_view key, float fallback) {
        return static_cast<float>(document.GetFloat(table, key, fallback));
    };
    out.leftHandKey = static_cast<std::uint32_t>(document.GetInt("DualWield", "iLeftHandKey", out.leftHandKey));
    out.leftHandButton = kPadChoices[PadChoiceOf(document.GetString("DualWield", "sLeftHandButton", out.leftHandButton.name))];
    out.toggleKey = document.GetBool("DualWield", "bToggleKey", out.toggleKey);
    out.notifications = document.GetBool("DualWield", "bNotifications", out.notifications);
    out.npcs = document.GetBool("DualWield", "bNPCs", out.npcs);
    out.companions = document.GetBool("DualWield", "bCompanions", out.companions);
    out.secondPistolChance = static_cast<std::uint32_t>(std::clamp<std::int64_t>(document.GetInt("DualWield", "iSecondPistolChance", 25), 0, 100));
    out.heavyWeapons = document.GetBool("DualWield", "bHeavyWeapons", out.heavyWeapons);
    out.logInput = document.GetBool("DualWield", "bLogInput", out.logInput);
    out.semiAutoSeconds = number("DualWield", "fSemiAutoSeconds", out.semiAutoSeconds);
    out.raiseSeconds = number("DualWield", "fRaiseSeconds", out.raiseSeconds);
    out.reloadPenalty = 1.0F + static_cast<float>(ReloadPenaltyPercent(document.GetInt("DualWield", "iReloadPenalty", 25))) / 100.0F;
    out.pose.lowerSeconds = number("Pose", "fLowerSeconds", out.pose.lowerSeconds);
    out.pose.lowerDistance = number("Pose", "fLowerDistance", out.pose.lowerDistance);
    out.pose.lowerDegrees = number("Pose", "fLowerDegrees", out.pose.lowerDegrees);
    out.pose.lowerOutDegrees = number("Pose", "fLowerOutDegrees", out.pose.lowerOutDegrees);
    out.pose.kickSeconds = number("Pose", "fKickSeconds", out.pose.kickSeconds);
    out.pose.kickDegrees = number("Pose", "fKickDegrees", out.pose.kickDegrees);
    out.pose.kickBack = number("Pose", "fKickBack", out.pose.kickBack);
    out.pose.spread = number("Pose", "fSpread", out.pose.spread);
    out.pose.gap = number("Pose", "fGap", out.pose.gap);
    out.pose.swingSeconds = number("Pose", "fSwingSeconds", out.pose.swingSeconds);
    out.pose.swingDegrees = number("Pose", "fSwingDegrees", out.pose.swingDegrees);
    out.pose.swingReach = number("Pose", "fSwingReach", out.pose.swingReach);
    out.pose.castSeconds = number("Pose", "fCastSeconds", out.pose.castSeconds);
    return out;
}

std::string DescribeHand(RE::Actor& actor, std::uint32_t index)
{
    const auto item = lefthand::Equipped(actor, index);
    const auto* data = Data(item);
    if (!data) return std::format("index{} none", index);
    return std::format("index{} {:08X} '{}' {} magazine {}/{} delay {:.3f} auto {} barrel {:.1f}", index, item.object->GetFormID(),
        RE::TESFullName::GetFullName(*item.object), grips::Name(KindOf(item)), Magazine(actor, index), data->ammoCapacity, data->attackDelaySec,
        data->flags.any(RE::WEAPON_FLAGS::kAutomatic), BarrelLength(actor, index));
}

void Dump(std::string_view why)
{
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) return;
    const auto* right = Data(lefthand::Equipped(*player, kRightIndex));
    spdlog::info("state: {}: {} | {} | rounds {} | left 3D {} | weapon state {} gun state {} | dual {} | weapons {} | spell hand {} cast {} | {}", why,
        DescribeHand(*player, kRightIndex), DescribeHand(*player, kLeftIndex), right && right->ammo ? player->GetInventoryObjectCount(right->ammo) : 0,
        lefthand::Has3D(*player), std::to_underlying(player->weaponState), std::to_underlying(player->gunState), PlayerDual(), WeaponOrder(*player),
        SpellHand(*player), LeftCasterState(*player), pose::Describe(*player));
    spdlog::info("state: {}", shadow::Describe(*player));
    for (const auto& [id, wielder] : wielders) {
        auto* actor = id == player->GetFormID() ? nullptr : RE::TESForm::GetFormByID<RE::Actor>(id);
        if (actor)
            spdlog::info("state: npc {:08X}: {} | {} | left shots {} | weapon state {} gun state {} | {}", id, DescribeHand(*actor, kRightIndex),
                DescribeHand(*actor, kLeftIndex), wielder.leftShots, std::to_underlying(actor->weaponState), std::to_underlying(actor->gunState),
                shadow::Describe(*actor));
    }
}

// Console test commands (cgf "B21_DualWield.<name>"): the hooks' inputs without a keyboard.
void ToggleLeftHand(std::monostate)
{
    F4SE::GetTaskInterface()->AddTask([] { lefthand::Toggle(); });
}

// The favorites wheel does not pause the game, and G is its own Left Hand key there.
void PressToggleKey()
{
    auto* player = RE::PlayerCharacter::GetSingleton();
    const auto* ui = RE::UI::GetSingleton();
    static const RE::BSFixedString favorites("FavoritesMenu"), workshop("WorkshopMenu");
    if (!player || !ui || ui->menuMode || ui->itemMenuMode.load_unchecked() || fusionui::fo4::menurefs::IsOpen(favorites) || fusionui::fo4::menurefs::IsOpen(workshop)) return;
    const auto held = lefthand::Equipped(*player, kLeftIndex);
    if (!held.object && !lefthand::Offhand() && putAway.left && TakeInLeft(*player, putAway.left, putAway.instance.get())) return;
    putAway = { .left = static_cast<RE::TESBoundObject*>(held.object), .instance = held.instanceData };
    lefthand::Toggle();
}

// The block key (Keybindings page; unbound at first), held: the hands guard (PlayerGuard). Game thread.
class BlockKey : public RE::BSInputEventUser {
    static constexpr const char* kIDs[]{ "Block", "BlockPad" };
    static int Code(const RE::ButtonEvent& event)
    {
        const auto code = static_cast<int>(event.idCode);
        switch (event.device.get()) {
        case RE::INPUT_DEVICE::kKeyboard: return code;
        case RE::INPUT_DEVICE::kMouse: return code >= 0 && code < 8 ? 256 + code : 0;
        case RE::INPUT_DEVICE::kGamepad: return fusionui::keys::FromGamepadMask(static_cast<unsigned>(code));
        default: return 0;
        }
    }
    // A controller chord's first button counts; the button being pressed does not.
    static int HeldModifiers(int code)
    {
        const int held = fusionui::keys::HeldModifiers();
        return fusionui::keys::HeldPadButton(held) == code ? held & 0xFF : held;
    }
    bool ShouldHandleEvent(const RE::InputEvent* event) override { return event && event->eventType == RE::INPUT_EVENT_TYPE::kButton; }
    void OnButtonEvent(const RE::ButtonEvent* event) override
    {
        const bool down = event->value != 0.0F;
        if (event->disabled || (down && event->heldDownSecs > 0.0F)) return;
        const int code = Code(*event);
        const bool bound = code && std::ranges::any_of(kIDs, [&](const char* id) {
            const auto [key, modifiers] = fusionui::keys::CurrentHotkey("B21_DualWield", id);
            return key == code && (!down || !modifiers || modifiers == HeldModifiers(code));
        });
        if (!bound) return;
        // A press over a menu stays the menu's; its release always lowers the guard.
        const auto* ui = RE::UI::GetSingleton();
        if (down && (!ui || ui->menuMode)) return;
        guarding.key = down;
    }
};
BlockKey blockKey;

void RegisterBlockKey()
{
    const auto add = [](const char* id, std::string label) {
        fusionui::keys::RegisterHandledHotkey("B21_DualWield", "Dual Wield", { id, std::move(label), 0 }, [](fusionui::keys::Binding& binding) {
            binding.trigger = "hold";
            binding.contexts = { "Gameplay" };
            binding.conditions = i18n::Text("A melee weapon or fists in either hand, drawn. Does nothing with two guns.");
        });
    };
    add("Block", i18n::Text("Block (hold)"));
    add("BlockPad", i18n::Text("Block (hold, controller)"));
    fusionframework::input::Register(&blockKey);
}

void RegisterToggleKey()
{
    const auto add = [](const char* id, std::string label, int key) {
        fusionui::keys::RegisterHotkey("B21_DualWield", "Dual Wield", { id, std::move(label), key }, &PressToggleKey);
    };
    add("ToggleLeftHand", i18n::Text("Put away or draw the offhand weapon"), 'G');
    add("ToggleLeftHandPad", i18n::Text("Put away or draw the offhand weapon (controller)"), 0);
}

void PullTrigger(std::monostate, std::int32_t held)
{
    F4SE::GetTaskInterface()->AddTask([held] {
        trigger.pressed = trigger.held = held != 0;
    });
}

void Reload(std::monostate)
{
    F4SE::GetTaskInterface()->AddTask([] { trigger.reload = true; });
}

void DoAction(std::monostate, std::int32_t action)
{
    F4SE::GetTaskInterface()->AddTask([action] {
        const bool done = RE::PlayerControls::GetSingleton()->DoAction(static_cast<RE::DEFAULT_OBJECT>(action), RE::ActionInput::ACTIONPRIORITY::kTry);
        spdlog::info("state: action {:#x} -> {}", action, done);
    });
}

void Tune(std::monostate, std::int32_t index, float value)
{
    float* fields[]{ &settings.pose.lowerSeconds, &settings.pose.lowerDistance, &settings.pose.lowerDegrees, &settings.pose.kickSeconds,
        &settings.pose.kickDegrees, &settings.pose.kickBack, &settings.pose.spread, &settings.pose.gap };
    if (index == 8) settings.pose.barrelAxis = static_cast<std::uint32_t>(value) % 3;
    else if (index == 9) settings.pose.hold = value != 0;
    else if (index == 10) settings.pose.lowerOutDegrees = value;
    else if (index == 11) settings.pose.pipboy = static_cast<std::uint32_t>(value) % 3;
    else if (index == 12) {
        // The Pip-Boy up for `value` seconds: nothing else can press its key in a test session, and Papyrus is
        // paused while it is up, so it comes down by itself.
        F4SE::GetTaskInterface()->AddTask([] {
            if (auto* manager = RE::PipboyManager::GetSingleton()) manager->PlayPipboyOpenAnim(RE::BSFixedString("PipboyMenu"));
        });
        std::thread([value] {
            std::this_thread::sleep_for(std::chrono::duration<float>(value));
            F4SE::GetTaskInterface()->AddTask([] {
                if (auto* manager = RE::PipboyManager::GetSingleton()) manager->PlayPipboyCloseAnim(false);
            });
        }).detach();
        return;
    }
    else if (index == 13) settings.pose.swingSeconds = value;
    else if (index == 14) settings.pose.swingDegrees = value;
    else if (index == 15) settings.pose.swingReach = value;
    else if (index == 17) settings.heavyWeapons = value != 0;
    else if (index == 18) settings.pose.castSeconds = value;
    else if (index == 21) settings.logInput = value != 0;
    else if (index == 34) settings.pose.hips = value != 0;
    else if (index == 33) {
        // The block key held (non-zero) or let go, without a key bound to it.
        F4SE::GetTaskInterface()->AddTask([value] { guarding.key = value != 0; });
        return;
    }
    else if (index == 23) mouseSeconds = value;
    else if (index == 26) keyGap = value;
    else if (index == 27) {
        shadow::Enable(value != 0);
        return;
    }
    else if (index == 28) {
        shadow::LogEvents(value != 0);
        return;
    }
    else if (index == 29 || index == 30) {
        F4SE::GetTaskInterface()->AddTask([index, value] { shadow::Replay(static_cast<std::size_t>(value), index == 30); });
        return;
    }
    else if (index == 31) {
        shadow::Trace(value);
        return;
    }
    else if (index == 25) {
        if (value > 0 && value < 256) PressKey(static_cast<std::uint32_t>(value));
        return;
    }
    else if (index == 22) {
        F4SE::GetTaskInterface()->AddTask([value] { mouseDown = static_cast<std::uint8_t>(value) & 3, mouseHold = mouseSeconds; });
        return;
    }
    else if (index == 16) {
        F4SE::GetTaskInterface()->AddTask([value] { meleeHold = value, meleeHeld = 0; });
        return;
    }
    else if (index == 24) {
        F4SE::GetTaskInterface()->AddTask([value] {
            static int count{};
            if (auto* player = RE::PlayerCharacter::GetSingleton()) pose::Record(*player, std::format("rec{}", ++count), value);
        });
        return;
    }
    else if (index < 0 || index >= static_cast<std::int32_t>(std::size(fields))) return;
    else *fields[index] = value;
    pose::Configure(settings.pose);
}

void DumpState(std::monostate)
{
    F4SE::GetTaskInterface()->AddTask([] { Dump("dump"); });
}

// The player's own pick for the left hand: any weapon from the inventory beside the right hand's. Picking what the
// hand holds empties it. Game thread.
void PutInLeft(RE::TESBoundObject* object)
{
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!enabled || !player || !object) return;
    if (object == lefthand::Equipped(*player, kLeftIndex).object) {
        lefthand::Unequip(*player);
        spdlog::info("state: left hand emptied");
        return;
    }
    TakeInLeft(*player, object);
}

// The free stack holding this very copy, else (merged into an identical stack, or gone) FreeStack's first free one.
std::optional<std::uint32_t> StackOf(RE::Actor& actor, const RE::TESBoundObject* object, const RE::TBO_InstanceData* instance)
{
    if (instance && actor.inventoryList) {
        RE::BSAutoReadLock lock{ actor.inventoryList->rwLock };
        for (const auto& item : actor.inventoryList->data) {
            if (item.object != object) continue;
            std::uint32_t index{};
            for (auto* stack = item.stackData.get(); stack; stack = stack->nextStack.get(), ++index)
                if ((!stack->IsEquipped() || stack->GetCount() > 1) && item.GetInstanceData(index) == instance) return index;
        }
    }
    return lefthand::FreeStack(actor, object);
}

bool TakeInLeft(RE::Actor& player, RE::TESBoundObject* object, const RE::TBO_InstanceData* instance)
{
    const bool weapons = Pairs({ object, nullptr }) && Pairs(lefthand::Equipped(player, kRightIndex));
    const auto stack = weapons ? StackOf(player, object, instance) : std::nullopt;
    // Before the equip, which asks for the body's weapon animations (WeaponKeywords); Update clears a refused one.
    if (stack && !Gun({ object, nullptr })) ourMelee = object;
    const bool done = stack && lefthand::Equip(player, object, *stack);
    if (done) LeftEquipped(player, { object, *stack });
    spdlog::info("state: take left {:08X} -> {}", object->GetFormID(), done);
    return done;
}

void TakeLeft(std::monostate, std::int32_t formID)
{
    F4SE::GetTaskInterface()->AddTask([formID] { PutInLeft(RE::TESForm::GetFormByID<RE::TESBoundObject>(static_cast<std::uint32_t>(formID))); });
}

// The arm of the view in use, as Grips.inc rows for `kind` (grips::Kind's number): tools/grips_from_log.py.
// `from`: bit 0 the left arm as it is (else the right arm reflected), bit 1 a third-person capture is the raised stance.
void SaveGrip(std::monostate, std::int32_t kind, std::int32_t from)
{
    F4SE::GetTaskInterface()->AddTask([kind, from] {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (player && kind > 0 && kind < static_cast<std::int32_t>(std::size(grips::kNames)))
            pose::Capture(*player, grips::Name(static_cast<grips::Kind>(kind)), (from & 1) != 0, (from & 2) != 0);
    });
}

}  // namespace

bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm)
{
    vm->BindNativeMethod("B21_DualWield", "ToggleLeftHand", ToggleLeftHand, false, false);
    vm->BindNativeMethod("B21_DualWield", "PullTrigger", PullTrigger, false, false);
    vm->BindNativeMethod("B21_DualWield", "Reload", Reload, false, false);
    vm->BindNativeMethod("B21_DualWield", "DoAction", DoAction, false, false);
    vm->BindNativeMethod("B21_DualWield", "Tune", Tune, false, false);
    vm->BindNativeMethod("B21_DualWield", "DumpState", DumpState, false, false);
    vm->BindNativeMethod("B21_DualWield", "TakeLeft", TakeLeft, false, false);
    vm->BindNativeMethod("B21_DualWield", "SaveGrip", SaveGrip, false, false);
    return true;
}

fusionframework::config::Store& SettingsStore()
{
    static fusionframework::config::Store store{ fusionframework::config::PluginTomlPath("B21_DualWield"), kShippedText };
    return store;
}

void ClearReloadPenalty()
{
    if (auto* player = RE::PlayerCharacter::GetSingleton()) SlowReloads(*player, false);
}

void BeforeLoad()
{
    interruptedBurst = nullptr;
    wielders.clear();
    tried.clear();
    kept = putAway = {};
    trigger = {};
    attackButtons = {};
    guarding = {};
    bothReloadAsked = 0;
}

void Load()
{
    settings = ReadSettings();
    pose::Configure(settings.pose);
    auto* forms = RE::TESDataHandler::GetSingleton();
    pistolKeyword = forms->LookupForm<RE::BGSKeyword>(0x04A0A0, "Fallout4.esm");
    settlers = forms->LookupForm<RE::TESFaction>(0x0337F3, "Fallout4.esm");
    heavyKeyword = forms->LookupForm<RE::BGSKeyword>(0x04A0A3, "Fallout4.esm");
    for (std::size_t i = 0; i < std::size(kShoulderIDs); ++i) shoulderKeywords[i] = forms->LookupForm<RE::BGSKeyword>(kShoulderIDs[i], "Fallout4.esm");
    for (std::size_t i = 0; i < std::size(kHipIDs); ++i) hipKeywords[i] = forms->LookupForm<RE::BGSKeyword>(kHipIDs[i], "Fallout4.esm");
    if (!lefthand::Available() || !pistolKeyword) {
        spdlog::error("FO4's hand slots or pistol keyword are missing; dual wielding is off");
        return;
    }
    if (!pose::Install()) {
        spdlog::error("the skeleton hook failed; dual wielding is off");
        return;
    }
    if (!lefthand::AddAttackHandler(kLeftAttackOrder, &LeftAttack)) {
        spdlog::error("the left trigger hook failed; dual wielding is off");
        return;
    }
    if (!fusionframework::hooks::Install({ RE::ID::PlayerCharacter::ShowPipboyLight, reinterpret_cast<void*>(&ShowPipboyLight), reinterpret_cast<void**>(&originalShowPipboyLight) },
            "headlamp"))
        spdlog::error("a minigun in the left hand can take the headlamp");
    if (!fusionframework::hooks::Install({ ids::WeaponKeywords, reinterpret_cast<void*>(&WeaponKeywords), reinterpret_cast<void**>(&originalWeaponKeywords) },
            "weapon animations")) {
        spdlog::error("the weapon animation hook failed; dual wielding is off");
        return;
    }
    const fusionframework::hooks::Hook vatsHooks[]{
        { ids::QueueVatsAction, reinterpret_cast<void*>(&QueueAction), reinterpret_cast<void**>(&originalQueueAction) },
        { ids::WeaponAttackAP, reinterpret_cast<void*>(&WeaponAP), reinterpret_cast<void**>(&originalWeaponAP) },
        { ids::VatsWeaponFired, reinterpret_cast<void*>(&VatsFired), reinterpret_cast<void**>(&originalVatsFired) },
        { RE::ID::Actor::PerformAction, reinterpret_cast<void*>(&PerformAction), reinterpret_cast<void**>(&originalPerformAction) },
        { RE::ID::TESObjectWEAP::Fire, reinterpret_cast<void*>(&FireWeapon), reinterpret_cast<void**>(&originalFire) }
    };
    if (!fusionframework::hooks::Install(vatsHooks, "dual VATS")) spdlog::error("paired VATS shots are off");
    // Without it the left arm mirrors the right one, as before the shadow.
    if (!shadow::Install()) spdlog::error("the graph hooks failed; the left arm mirrors the right one");
    fusionframework::actors::BeforeAmmo(0, &BeforeAmmo);
    fusionframework::actors::AfterAmmo(0, &AfterAmmo);
    if (!fusionframework::actors::Install()) spdlog::error("failed to install the shared core callbacks");
    using fusionframework::input::Button;
    if (!fusionframework::input::AddButtonHandler(Button::kReadyWeapon, kButtonOrder, &ReadyWeapon) ||
        !fusionframework::input::AddButtonHandler(Button::kAttackBlock, kButtonOrder, &AttackEvent) ||
        !fusionframework::input::AddButtonObserver(Button::kAttackBlock, kButtonOrder, &AttackLogged) ||
        !fusionframework::input::AddButtonHandler(Button::kMeleeThrow, kButtonOrder, &MeleeThrow)) {
        spdlog::error("the button hooks failed; dual wielding is off");
        return;
    }
    enabled = true;
    REL::Relocation<std::uintptr_t> player{ RE::VTABLE::PlayerCharacter[0] };
    // The player may already be moving, so the original is stored before the slot is written.
    originalModifyMovement = reinterpret_cast<ModifyMovement>(reinterpret_cast<const std::uintptr_t*>(player.address())[0x125]);
    player.write_vfunc(0x125, &LeftRecoil);
    leftclip::Install();
    lefthand::AddKey(settings.leftHandKey);
    lefthand::SetPadButton({ settings.leftHandButton.button, settings.leftHandButton.view });
    if (settings.toggleKey) RegisterToggleKey();
    RegisterBlockKey();
    lefthand::SetNotices(settings.notifications);
    lefthand::AddRule({ &PickLeft, &LeftEquipped });
    lefthand::AddOffhandRule({ &TakesOffhand, nullptr });
    fusionframework::task::Every(std::chrono::milliseconds(16), &Playing, &Tick);
    spdlog::info("dual wielding on (left-hand key {:#x}, button {}, NPCs {}, second pistol {}%, companions {}, heavy weapons {})", settings.leftHandKey,
        settings.leftHandButton.name, settings.npcs ? "on" : "off", settings.secondPistolChance, settings.companions ? "on" : "off", settings.heavyWeapons ? "on" : "off");
}
}  // namespace dw
