#pragma once

#include "DualWieldRules.h"
#include "PoseRules.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The left weapon's own animation. Per actor holding a left gun, a second character graph (the actor's own behavior
// projects, on hidden copies of its skeletons) holds the left weapon the way the right arm would: its subgraph is the
// one the left weapon's keywords pick, its variables are the actor's every frame, and it gets the actor's graph events
// but the right gun's shots and reloads, which it never plays. Pose.cpp reflects its right arm and Weapon bone onto
// the left arm. The left gun's parts (slide, magazine, trigger) are bones of the character graph: the shadow's graph
// moves the left 3D's.
namespace dw::shadow {
// The shadow's right arm and Weapon bone this frame, each in the view's frame (Pose.cpp Frame: the Camera bone in
// first person, the chest's place with the skeleton's facing in third). `names[i]` is the bone at `places[i]`; a new
// generation can order them differently.
// The published bones are both arms from their collarbones down. `shown`: kOwn is for its own left arm and Weapon
// bone, which an "_l" clip moves. `melee`: it holds a melee weapon (the left arm mirrors none: it keeps its grip and
// swings). `rightTwin`: the actor's own graph plays an "_r" twin.
struct Arm {
    std::uint32_t generation{};
    std::shared_ptr<const std::vector<std::string>> names;
    std::vector<pose::Transform> places;
    LeftArm shown{};
    bool melee{}, rightTwin{};
    // A melee weapon that swings on its own animation (Swings).
    bool swings{};
};

// Game data ready: hooks the graph update and graph events. False when a hook failed (logged); there is no shadow then.
bool Install();
// Game thread, every tick for an actor with a left weapon: the weapon the shadow holds (it plays "_l" twins), and the
// actor's own graphs play "_r" twins; `on` false drops both. `rightMelee`: the right hand holds a melee weapon (its
// attack events are swings). `pairsFire`: both guns fire one shot a press (no automatic or hold-to-power), so a fire
// both hands authored may pair.
void Follow(RE::Actor& actor, const RE::BGSObjectInstance& left, bool on, bool rightMelee, bool pairsFire);
// Game thread: the actor is gone, or a game is about to load (every shadow).
void Drop(std::uint32_t actor);
void Reset();
// The actor's graph has an item in its hand for an animation (ItemInHandEvent: a stimpak, a Stealth Boy).
bool Activating(const RE::Actor& actor);
// The left gun's fire starts with `start` (FireEventsOf: attackStart plays one shot, attackStartAuto loops its automatic
// fire until StopFire) / its fire ends with `release` (LeftFireEnds) / it reloads, its reload `penalty` times as long
// as the gun's own.
void Fire(const RE::Actor& actor, std::string_view start);
void StopFire(const RE::Actor& actor, std::string_view release);
void Reload(const RE::Actor& actor, float penalty);
// Game thread, every tick: the left gun's rounds and its charge (0 to 1) for the display and sounds of its own graph. The
// engine writes both to the right weapon's graph only.
void Meter(std::uint32_t actor, std::uint32_t rounds, float power);
// The actor's shadow plays the left gun's own animation (its subgraph is in).
bool Loaded(std::uint32_t actor);
// Its reload put the rounds in since the last ask (the graph's ReloadComplete).
bool Reloaded(std::uint32_t actor);
// The shots its graph fired (WeaponFire) since the last ask.
std::uint32_t Shots(std::uint32_t actor);
// Game thread (refreshed by Follow every half second): the actions both hands authored, and those the left hand did
// (dw::Bit of dw::Action).
std::uint32_t Pairs(std::uint32_t actor);
// Whether a reload both hands authored starts on both, from now on: only while both guns need one (ReloadsTogether).
void ReloadTogether(std::uint32_t actor, bool together);
std::uint32_t LeftActions(std::uint32_t actor);
// The actions the right hand started that the shadow started too, as one pair, since the last ask.
std::uint32_t Joined(std::uint32_t actor);
// The shadow plays the left melee weapon's own idle and swings (one- and two-handed ones; fists and rippers keep the
// stored grip). / Its last swing is still on and takes no next one yet.
bool Swings(std::uint32_t actor);
bool Swinging(std::uint32_t actor);
// Its swing has not ended yet (attackStop): its graph starts a power attack only once it has.
bool Attacking(std::uint32_t actor);
// Its graph ended a block on its own (blockStop) since the last ask.
bool TakeBlockOver(std::uint32_t actor);
// The shadow's own swings (weaponSwing) and hits (HitFrame) since the last ask.
struct Strikes {
    std::uint32_t swings{}, hits{};
};
Strikes TakeStrikes(std::uint32_t actor);
// Any thread: the arm of the actor's shadow in that view; false while it has none.
bool Read(std::uint32_t actor, bool firstPerson, Arm& arm);
// Test aids: logging every graph event of the player; the player's `index`-th distinct event since the log was turned
// on, again, to the player's shadow (`weapon` false) or to its left weapon graphs; the shadows on or off.
void LogEvents(bool on);
void Replay(std::size_t index, bool weapon);
void Enable(bool on);
// Test aid: for `seconds`, a `trace:` line per shadow step: both real hands, the shadow's hand, the left gun's
// slide, magazine and trigger.
void Trace(float seconds);
std::string Describe(const RE::Actor& actor);
}
