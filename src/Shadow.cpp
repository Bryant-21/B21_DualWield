#include "pch.h"
#include "Shadow.h"
#include "DualWieldRules.h"
#include "GameIDs.h"
#include "Pose.h"

#include "fusionframework/ClipSwap.h"
#include "fusionframework/Hooks.h"

#include <atomic>
#include <bit>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <span>
#include <unordered_map>

namespace dw::shadow {
namespace {

using Manager = RE::BSAnimationGraphManager;
using ManagerPtr = RE::BSTSmartPointer<Manager>;
using Holder = RE::IAnimationGraphManagerHolder;
using Keywords = RE::BSScrapArray<const RE::IKeywordFormBase*>;
using Projects = RE::BSScrapArray<RE::BSStaticStringT<260>>;

// A Projects as the engine fills it, read here without instantiating CommonLib's fixed-length string, which does not
// compile with warnings as errors (C4715). BSTArray.h: heap, data, capacity, then the size at 0x18 (the AE
// CreateAnimationGraphManager reads it there); each BSStaticStringT<260> is 280 bytes, its text pointer at 264.
struct ProjectList {
    RE::ScrapHeap* heap{};
    std::byte* data{};
    std::uint32_t capacity{};
    std::uint32_t size{};
    std::uint32_t count{};
    std::uint32_t pad{};
    ProjectList() = default;
    ProjectList(const ProjectList&) = delete;
    ~ProjectList()
    {
        if (data && heap) heap->Deallocate(data);
    }
    Projects& Engine() { return *reinterpret_cast<Projects*>(this); }
    const char* operator[](std::uint32_t index) const
    {
        const auto* text = index < count ? *reinterpret_cast<const char* const*>(data + 280 * index + 264) : nullptr;
        return text ? text : "";
    }
};
static_assert(sizeof(ProjectList) == 0x20 && offsetof(ProjectList, count) == 0x18);
using pose::Transform;

// BSAnimationUpdateData.
struct UpdateData {
    float delta{};
    const RE::NiPoint3* eye{};
    void* postChannelUpdate{};
    std::uint16_t minUpdateBones{};
    bool force{}, interpolate{}, visible{}, footIK{};
};
static_assert(sizeof(UpdateData) == 0x20);

// BSTSmallArray<T, 2> of 8-byte items the way the engine sets one up on its stack: local storage, nothing in it.
struct SmallArray {
    static constexpr std::uint32_t kLocal{ 0x80000000 };
    std::uint32_t capacity{ kLocal };
    std::uint32_t pad{};
    std::uint64_t storage[2]{};
    std::uint32_t size{};
    std::uint32_t pad2{};
    const std::uint64_t* data() const { return capacity & kLocal ? storage : reinterpret_cast<const std::uint64_t*>(storage[0]); }
};
static_assert(sizeof(SmallArray) == 0x20);

// The engine's SimpleAnimationGraphManagerHolder, its own vtable and all: its graphs have no reference behind them, so
// the shadow has no ragdoll and sends its annotations (sounds, footsteps, weapon fire) to nobody.
struct SimpleHolder {
    std::uintptr_t vtable{ REL::Relocation<std::uintptr_t>{ RE::VTABLE::SimpleAnimationGraphManagerHolder[0] }.address() };
    ManagerPtr manager;
    void* loadingTask{};
    Holder* Base() { return reinterpret_cast<Holder*>(this); }
};
static_assert(sizeof(SimpleHolder) == sizeof(RE::SimpleAnimationGraphManagerHolder));

// BShkbAnimationGraph; 0x3D0 bytes on AE 1.11.240 (WeaponAnimationGraphManagerHolder::
// ConstructAnimationGraph allocates as much). Build checks the skeleton root offset against the node it bound.
constexpr std::ptrdiff_t kBoneMapping = 0x2A0;   // BSTArray<BSFlattenedBoneRef{NiPointer<NiAVObject>, int}>
constexpr std::ptrdiff_t kProjectName = 0x360;   // BSFixedString
constexpr std::ptrdiff_t kProjectData = 0x370;   // BShkbHkxDB::ProjectDBData*
constexpr std::ptrdiff_t kBehavior = 0x378;      // hkRefPtr<hkbBehaviorGraph>
constexpr std::ptrdiff_t kSkeletonRoot = 0x388;  // NiPointer<NiAVObject>
// For Describe: pPhysicsWorld (a graph the physics step outputs), usNumBones (output last step), then bUpdate at +5 and
// bGenerate at +6.
constexpr std::ptrdiff_t kPhysicsWorld = 0x3B8;
constexpr std::ptrdiff_t kNumBones = 0x3C0;
constexpr std::ptrdiff_t kVariableNames = 0x78;  // ProjectDBData::mNameToVariableID
constexpr std::ptrdiff_t kEventNames = 0xA8;     // ProjectDBData's event ids by name, the same kind of map
constexpr std::ptrdiff_t kVariableSet = 0x110;   // hkbBehaviorGraph::m_variableValueSet
constexpr std::ptrdiff_t kWords = 0x10;          // hkbVariableValueSet::m_wordVariableValues, hkArray<hkbVariableValue>
// BSTEventSource<BSAnimationGraphEvent>: SetActiveGraph registers the manager there on both runtimes.
constexpr std::ptrdiff_t kGraphEvents = 0x68;
// The reference the graph's holder stands for (a TESObjectREFR*); none for the shadow's.
constexpr std::ptrdiff_t kHolderReference = 0x380;
// hkbContext m_character (+0) and m_rootBehavior (+8), hkbCharacter m_behaviorGraph (+0x80), hkbNode m_userData (+0x30,
// the BShkbAnimationGraph): the way GetTargetInfoImpl finds its graph on 1.10.163 and 1.11.240.
constexpr std::ptrdiff_t kContextCharacter = 0x0, kContextRootBehavior = 0x8, kCharacterBehavior = 0x80, kBehaviorGraphOwner = 0x30;
using VariableNames = RE::BSTHashMap<RE::BSFixedString, std::int32_t>;
static_assert(sizeof(VariableNames) == 0x30);
// BShkbAnimationGraph's BoneMappingA entry (BSFlattenedBoneRef): a bone tree and its bone, or a node and -1.
struct BoneRef {
    RE::NiPointer<RE::NiAVObject> object;
    std::int32_t bone;
};
static_assert(sizeof(BoneRef) == 16);
// BSBehaviorGraphExtraData ("BGED"): the weapon's graph project.
constexpr std::ptrdiff_t kGraphPath = 0x18;
// The graph's animation skeleton: CharacterInstance (hkbCharacter, 0x1C8) m_setup (+0x78) ->
// hkbCharacterSetup::m_animationSkeleton -> hkaSkeleton::m_bones (hkArray<hkaBone{hkStringPtr, hkBool}>).
// The project's (ProjectDBData::spLockedSetup) gave no bones (in game).
constexpr std::ptrdiff_t kCharacterSetup = 0x1C8 + 0x78;
constexpr std::ptrdiff_t kAnimationSkeleton = 0x20;
constexpr std::ptrdiff_t kSkeletonBones = 0x28;
// hkbClipGenerator::m_binding -> hkaAnimationBinding::m_blendHint (int8): 0 is a full pose, the rest additive layers.
constexpr std::ptrdiff_t kClipBinding = 0xE8, kBlendHint = 0x50;
// The BipedAnim slot of FusionFramework's left-hand 3D (HumanRace's shield).
constexpr std::size_t kLeftSlot = 29;

// BGSAnimationSubGraphDataSingleton::Role: a weapon's subgraph.
constexpr std::uint32_t kWeaponRole = 1;
constexpr std::int32_t kPriority = 0;
constexpr const char* kFirstPersonSkeleton = "Actors\\Character\\_1stPerson\\CharacterAssets\\skeleton.nif";
constexpr const char* kFirstPersonPowerArmor = "Actors\\PowerArmor\\_1stPerson\\CharacterAssets\\skeleton.nif";
constexpr const char* kThirdPersonSkeleton = "Actors\\Character\\CharacterAssets\\skeleton.nif";
constexpr std::string_view kViews[2]{ "3rd", "1st" };
// The right gun's own state: the shadow keeps its own.
constexpr std::string_view kOwnVariables[]{ "isFiring", "isReloading", "iAttackState", "IsAttackReady", "isAttackNotReady", "isAttacking",
    "weaponSpeedMult", "reloadSpeedMult", "iWeaponChargeMode" };
// The fire clips' annotation the engine's WeaponFireHandler fires a gun on: once per loop of an automatic's fire.
constexpr std::string_view kShot = "WeaponFire";
constexpr std::string_view kReloadEvents[]{ "reloadStart" };
// A new graph starts in its default state, not holding a weapon; the engine sends this on an equip (in game,
// the first event the player's graph got after the left equip).
constexpr std::string_view kEquipEvents[]{ "weapForceEquip" };
// The melee graphs do not know that one and stay in their start state: theirs, first person and third.
constexpr std::string_view kMeleeEquipEvents[]{ "weapForceEquip", "g_weaponForceEquipInstant", "g_weapForceEquipInstant" };
// A view switch with the weapons out: the graph turned to takes the weapon without the draw (weapForceEquip played the
// left gun's equip on every switch to third person). The 1st-person gun and melee graphs and the 3rd-person root know it.
// With the weapons away it gets none: equipped then, the draw that follows found it out already and played nothing.
constexpr std::string_view kInstantEquipEvents[]{ "g_weapForceEquipInstant", "g_weaponForceEquipInstant" };
// The reload clips' annotation the engine's ReloadCompleteHandler loads a gun on.
constexpr std::string_view kReloadDone = "ReloadComplete";
// A melee clip's annotations the engine swings and hits on (LeftWeaponEvent).
constexpr std::string_view kSwing = "weaponSwing", kHit = "HitFrame";
// A melee clip's annotation from which the next attack may start.
constexpr std::string_view kNextSwing = "attackWinStart";
// An "_r" twin must keep these where its original has them, or its hand would never load, fire or hit.
const std::string kRightRequired[]{ "ReloadComplete", "WeaponFire", "HitFrame" };
// How often the twins of both hands are looked at again (a new right weapon's subgraph, a left weapon's).
constexpr auto kTwinsEvery = std::chrono::milliseconds(500);

// The engine plays a graph's sounds through its holder's reference; the shadow's graphs and our own weapon graph have none,
// so WeaponAnimationGraphManagerHolder's event handler gets the left hand's here.
struct EngineSounds {
    // That holder from its event sink base on, the part its ProcessEvent reads (both runtimes).
    struct EngineSink {
        std::uintptr_t vtable{ REL::Relocation<std::uintptr_t>{ RE::VTABLE::WeaponAnimationGraphManagerHolder[1] }.address() };
        std::uint64_t pad[2]{};
        RE::ObjectRefHandle owner;
    } engine;
    static_assert(offsetof(EngineSink, owner) == 0x18);
    // The sound still on, which nothing else would stop once the graph is gone.
    RE::BSFixedString playing;
    void Send(const RE::BSAnimationGraphEvent& event)
    {
        if (SameName(event.tag.c_str(), "SoundPlay")) playing = event.payload;
        else if (SameName(event.tag.c_str(), "SoundStop")) playing = {};
        reinterpret_cast<RE::BSTEventSink<RE::BSAnimationGraphEvent>*>(&engine)->ProcessEvent(event, nullptr);
    }
    void Silence()
    {
        if (!playing.empty()) Send({ 0, RE::BSFixedString("SoundStop"), RE::BSFixedString(playing) });
    }
};

// The shadow's own graph events: only its weapon's sounds reach the actor.
struct GraphSink : RE::BSTEventSink<RE::BSAnimationGraphEvent> {
    EngineSounds sounds;
    std::uint32_t actor{};
    // `actionOver`: the newest shot, reload or attack sent its end event (EndsAction).
    // `nextSwing`: the swing that plays lets the next one start.
    // `blockOver`: the graph ended a block itself (blockStop), as it ends the engine's own once the raise has played.
    std::atomic<bool> reloaded{}, actionOver{}, nextSwing{}, blockOver{};
    std::atomic<std::uint32_t> shots{}, swings{}, hits{};
    RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent& event, RE::BSTEventSource<RE::BSAnimationGraphEvent>* source) override;
};

// Our own left weapon graph's events: its sounds (a Gauss rifle's charge), and the bones it hides and shows, looked up in the left 3D: the engine's handler finds them by name on the whole actor, the right gun's first.
struct WeaponSink : RE::BSTEventSink<RE::BSAnimationGraphEvent> {
    EngineSounds sounds;
    RE::NiPointer<RE::NiAVObject> gun;
    RE::BSEventNotifyControl ProcessEvent(const RE::BSAnimationGraphEvent& event, RE::BSTEventSource<RE::BSAnimationGraphEvent>* source) override;
};

struct View {
    RE::NiPointer<RE::NiNode> skeleton;
    RE::BSFlattenedBoneTree* tree{};
    // The published bones (the right arm from its collarbone down, Weapon among them): tree indices, or nodes when the
    // skeleton is no flattened tree; and the anchor of the view's frame.
    std::vector<std::int32_t> bones;
    std::vector<RE::NiAVObject*> nodes;
    std::shared_ptr<const std::vector<std::string>> names;
    std::int32_t anchorBone{ -1 };
    RE::NiAVObject* anchor{};
    // Word variables taken from the actor's graph each frame; the left gun's speeds.
    std::vector<std::int32_t> copied;
    std::int32_t speedWord{ -1 }, reloadWord{ -1 };
    // The left weapon's graph in this view: ours, bound to the left 3D (`weaponOn`), or the engine's own, adopted.
    // Ours is built away from the step lock and swapped in, so it lives on the heap (BindWeapon).
    std::unique_ptr<SimpleHolder> weapon;
    WeaponSink weaponSink;
    // The weapon graph's iWeaponCharge and fWeaponPower.
    std::int32_t roundsWord{ -1 }, powerWord{ -1 };
    const RE::NiAVObject* weaponOn{};
    ManagerPtr adopted;
    // The adopted graph's holder, kept as long as the graph: it registers itself on the graph's events and its
    // destructor never unregisters, so a graph that outlived it broadcast to freed memory.
    RE::BSTSmartPointer<RE::WeaponAnimationGraphManagerHolder> adoptedHolder;
    bool weaponTried{};
    // The shadow graph's bone-mapping entries pointed at the left 3D's part nodes (MapParts), with what they held.
    std::vector<std::pair<std::uint32_t, BoneRef>> parts;
    // Published under Shadow::publishLock.
    std::uint32_t generation{};
    std::vector<Transform> places;
    std::uint32_t updates{};
    LeftArm shown{};
    bool rightTwin{};
};

struct Shadow {
    std::uint32_t actor{};
    RE::ObjectRefHandle owner;
    const Holder* key{};
    std::atomic<Manager*> ownerManager{};
    const RE::TESForm* weapon{};
    const RE::TBO_InstanceData* instance{};
    float speed{ 1 }, reloadSpeed{ 1 };
    std::atomic<float> reloadPenalty{ 1 };
    // Meter.
    std::atomic<std::uint32_t> rounds{};
    std::atomic<float> power{};
    GraphSink sink;
    SimpleHolder holder;
    std::uint32_t viewCount{};
    View views[2];
    // Its manager's graphs, fixed once built.
    const void* graphs[2]{};
    SmallArray handles, ids;
    std::atomic<bool> loaded{}, swinging{}, attacking{};
    // The engine's holders of the left weapon's graph, per view, while ours plays instead: their updates are skipped.
    std::array<std::atomic<const Holder*>, 2> muted{};
    bool melee{}, swings{};
    // Authored hands (Follow, game thread): the actions both hands authored and the left hand's own, as dw::Bit;
    // the actions a right-hand event started on both graphs since DualWield last asked.
    std::atomic<std::uint32_t> pairs{}, joined{};
    std::atomic<bool> reloadTogether{}, reloadJoined{};  // the next reload is a pair; the running one is
    std::uint32_t leftActions{};
    std::atomic<bool> rightMelee{}, pairsFire{};
    std::chrono::steady_clock::time_point twinsAt{};
    // Step only: the newest shot, reload or attack clip and its time last step; the clips logged, each once.
    const void* actionClip{};
    float actionTime{};
    std::set<std::string> logged;
    // The left fire loops until its release event, which then is its end event.
    std::atomic<bool> fireLoops{};
    // Step (the actor's animation update) against Follow and Release (the game thread).
    std::mutex stepLock;
    bool released{};
    std::mutex publishLock;
    // Activate from Step and from OnEvent (any thread): a second switch to the same graph would restart it. Events into
    // the shadow's manager take it too, against Release.
    std::mutex activateLock;
};

using UpdateFn = bool (*)(Holder*, const UpdateData&);
using EventFn = std::uint32_t (*)(Manager*, const RE::BSFixedString&);
UpdateFn originalUpdate{};
EventFn originalEvent{};
using OutputFn = RE::BSEventNotifyControl (*)(Manager*, const RE::BSAnimationGraphEvent&, RE::BSTEventSource<RE::BSAnimationGraphEvent>*);
OutputFn originalOutput{};
using ActivateFn = bool (*)(Manager*, std::uint32_t);
ActivateFn originalActivate{};
// The player's manager (the one with a graph for each view) and the view the game last turned it to.
std::atomic<const Manager*> playerManager{};
std::atomic<std::uint32_t> playerView{};

// Only the game's own switches come through here: the shadow's go to originalActivate.
bool OnActivate(Manager* manager, std::uint32_t index)
{
    const bool done = originalActivate(manager, index);
    if (manager && manager->graph.size() > 1) playerView = manager->activeGraph, playerManager = manager;
    return done;
}

// The view the actor's manager is in. Not its activeGraph as it stands: Full Body First Person writes the other view's
// graph there for the length of each body update and event, and a shadow that turned with it began its equip anew
// every frame, so the left arm never moved.
std::uint32_t ViewOf(const Manager& manager)
{
    return playerManager == &manager ? playerView.load() : manager.activeGraph;
}

std::shared_mutex tableLock;
std::vector<std::shared_ptr<Shadow>> table;
std::atomic<std::size_t> tableSize{};
std::atomic<bool> logEvents{}, enabled{ true };
// Game thread: one build per left weapon and actor; a failed one leaves the mirror until the weapon, the actor's 3D or
// its graph manager changes (a build fails on a manager or skeleton not ready yet).
struct Failed {
    const RE::TESForm* weapon{};
    const RE::NiAVObject* root{};
    const void* manager{};
    std::size_t graphs{};
    bool operator==(const Failed&) const = default;
};
std::unordered_map<std::uint32_t, Failed> failedFor;
// The managers whose graph has an item in the actor's hand (ItemInHandEvent), from when. Any thread. A manager freed
// before the item left is let go after kActivationLimit; no use of FO4's runs that long.
std::mutex activationLock;
std::vector<std::pair<const Manager*, std::chrono::steady_clock::time_point>> activations;
constexpr auto kActivationLimit = std::chrono::seconds(15);
std::mutex seenLock;
std::vector<std::string> seenEvents;
std::uint32_t generations{};

RE::BSEventNotifyControl GraphSink::ProcessEvent(const RE::BSAnimationGraphEvent& event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*)
{
    const std::string_view tag = event.tag.c_str() ? event.tag.c_str() : "";
    if (logEvents.load(std::memory_order_relaxed)) spdlog::info("graph: {:08X}'s shadow sent '{}'", actor, tag);
    if ((SameName(tag, "SoundPlay") || SameName(tag, "SoundStop")) && event.payload.c_str() && LeftHandSound(event.payload.c_str())) sounds.Send(event);
    if (SameName(tag, kNextSwing)) nextSwing.store(true, std::memory_order_relaxed);
    if (SameName(tag, "blockStop")) blockOver.store(true, std::memory_order_relaxed);
    if (EndsAction(tag)) actionOver.store(true, std::memory_order_relaxed);
    if (SameName(tag, kReloadDone)) reloaded.store(true, std::memory_order_relaxed);
    else if (SameName(tag, kShot)) shots.fetch_add(1, std::memory_order_relaxed);
    else if (SameName(tag, kSwing)) swings.fetch_add(1, std::memory_order_relaxed);
    else if (SameName(tag, kHit)) hits.fetch_add(1, std::memory_order_relaxed);
    return RE::BSEventNotifyControl::kContinue;
}

RE::BSEventNotifyControl WeaponSink::ProcessEvent(const RE::BSAnimationGraphEvent& event, RE::BSTEventSource<RE::BSAnimationGraphEvent>*)
{
    const std::string_view tag = event.tag.c_str() ? event.tag.c_str() : "";
    if (logEvents.load(std::memory_order_relaxed)) spdlog::info("graph: the left weapon's sent '{}' '{}'", tag, event.payload.c_str() ? event.payload.c_str() : "");
    if (const bool cull = SameName(tag, "CullBone"); cull || SameName(tag, "UncullBone")) {
        if (auto* bone = gun && !event.payload.empty() ? gun->GetObjectByName(event.payload) : nullptr) bone->SetAppCulled(cull);
        return RE::BSEventNotifyControl::kContinue;
    }
    sounds.Send(event);
    return RE::BSEventNotifyControl::kContinue;
}

template <class T>
T At(const void* base, std::ptrdiff_t offset)
{
    return *reinterpret_cast<const T*>(static_cast<const std::byte*>(base) + offset);
}

bool Listed(std::span<const std::string_view> list, std::string_view name)
{
    return std::ranges::any_of(list, [&](std::string_view entry) { return SameName(entry, name); });
}

const void* Graph(const Manager& manager, std::uint32_t index)
{
    return index < manager.graph.size() ? manager.graph[index].get() : nullptr;
}

RE::BSTEventSource<RE::BSAnimationGraphEvent>& Events(const void* graph)
{
    return *reinterpret_cast<RE::BSTEventSource<RE::BSAnimationGraphEvent>*>(const_cast<std::byte*>(static_cast<const std::byte*>(graph)) + kGraphEvents);
}

std::span<std::uint32_t> Words(const void* graph)
{
    const auto* behavior = graph ? At<const std::byte*>(graph, kBehavior) : nullptr;
    const auto* set = behavior ? At<const std::byte*>(behavior, kVariableSet) : nullptr;
    auto* data = set ? At<std::uint32_t*>(set, kWords) : nullptr;
    const auto size = set ? At<std::int32_t>(set, kWords + 8) : 0;
    return data && size > 0 ? std::span{ data, static_cast<std::size_t>(size) } : std::span<std::uint32_t>{};
}

ManagerPtr ManagerOf(const Holder& holder)
{
    ManagerPtr out;
    holder.GetAnimationGraphManagerImpl(out);
    return out;
}

const Holder* HolderOf(const RE::Actor& actor)
{
    return static_cast<const Holder*>(&actor);
}

bool Under(const RE::NiAVObject* node, const RE::NiAVObject* root)
{
    for (; node && root; node = node->parent)
        if (node == root) return true;
    return false;
}

// What a graph moves: its project, the root it is bound to and where its bones are (log).
std::string DescribeGraph(const void* graph, const RE::NiAVObject* own)
{
    if (!graph) return "no graph";
    const auto& name = *reinterpret_cast<const RE::BSFixedString*>(static_cast<const std::byte*>(graph) + kProjectName);
    const auto* root = At<RE::NiAVObject*>(graph, kSkeletonRoot);
    const auto* mapping = At<const std::byte*>(graph, kBoneMapping);
    const auto count = At<std::uint32_t>(graph, kBoneMapping + 0x10);
    std::uint32_t inside = 0, unmapped = 0;
    std::string outside;
    for (std::uint32_t i = 0; mapping && i < count; ++i) {
        const auto* object = At<RE::NiAVObject*>(mapping, i * 16);
        const auto bone = At<std::int32_t>(mapping, i * 16 + 8);
        const RE::NiAVObject* node = object;
        if (object && bone >= 0) {
            const auto* tree = static_cast<const RE::BSFlattenedBoneTree*>(object);
            node = bone < tree->boneCount ? tree->bone[bone].node.get() : nullptr;
        }
        if (!node) ++unmapped;
        else if (Under(node, own)) ++inside;
        else if (outside.size() < 300) outside += std::format(" {}", node->name.c_str());
    }
    return std::format("project '{}' bound to '{}', {} bones: {} in the left 3D, {} unmapped, elsewhere:{}", name.c_str() ? name.c_str() : "",
        root ? root->name.c_str() : "none", count, inside, unmapped, outside.empty() ? " none" : outside);
}

// The graph's animation skeleton's bone names, in bone-mapping order.
std::vector<std::string_view> BoneNames(const void* graph)
{
    const auto* setup = graph ? At<const std::byte*>(graph, kCharacterSetup) : nullptr;
    const auto* skeleton = setup ? At<const std::byte*>(setup, kAnimationSkeleton) : nullptr;
    const auto* bones = skeleton ? At<const std::byte*>(skeleton, kSkeletonBones) : nullptr;
    const auto count = skeleton ? At<std::int32_t>(skeleton, kSkeletonBones + 8) : 0;
    std::vector<std::string_view> names;
    for (std::int32_t i = 0; bones && i < count; ++i) {
        // hkStringPtr keeps an ownership flag in its lowest bit.
        const auto* text = reinterpret_cast<const char*>(At<std::uintptr_t>(bones, i * 16) & ~std::uintptr_t{ 1 });
        names.emplace_back(text ? text : "");
    }
    return names;
}

std::span<BoneRef> Mapping(const void* graph)
{
    auto* data = graph ? At<BoneRef*>(graph, kBoneMapping) : nullptr;
    const auto count = graph ? At<std::uint32_t>(graph, kBoneMapping + 0x10) : 0;
    return data ? std::span{ data, count } : std::span<BoneRef>{};
}

RE::NiPointer<RE::NiNode> firstPersonTemplate, powerArmorTemplate;

// The model database keys an entry by its path alone and gives every later demand the first loader's root, whatever its
// args: the player's first-person 3D is that root, every actor's third-person 3D a copy of the race skeleton's, and the
// engine needs both to be fade nodes (ShadowSceneNode::UpdateQueuedObjectLightingStart takes a BSFadeNode). The cache
// drops an entry a while after its last use, so a demand of ours could be the one that loads it.
RE::NiPointer<RE::NiNode> ReadSkeleton(const char* path)
{
    using Create_t = void (*)(RE::BSTSmartPointer<RE::BSResource::Stream>&, const char*, const RE::BSModelDB::DBTraits::ArgsType&,
        RE::NiPointer<RE::NiNode>&, std::uint32_t&);
    static REL::Relocation<Create_t> create{ ids::CreateModel };
    const auto file = _strnicmp(path, "meshes\\", 7) == 0 ? std::string(path) : std::string("Meshes\\") + path;
    RE::BSTSmartPointer<RE::BSResource::Stream> stream;
    if (RE::BSResource::GetOrCreateStream(file.c_str(), stream) != RE::BSResource::ErrorCode::kNone || !stream) return {};
    RE::NiPointer<RE::NiNode> model;
    std::uint32_t type = 0;
    create(stream, file.c_str(), RE::BSModelDB::DBTraits::ArgsType{}, model, type);
    return model;
}

RE::NiPointer<RE::NiNode> CopySkeleton(const RE::NiPointer<RE::NiNode>& model, const RE::BGSBodyPartData* parts)
{
    if (!model) return {};
    static REL::Relocation<RE::NiObject* (*)(RE::NiObject*)> clone{ RE::ID::NiObject::Clone };
    static REL::Relocation<RE::NiAVObject* (*)(RE::NiNode*)> flatten{ ids::ConvertNodeTree };
    auto* copy = clone(model.get());
    RE::NiPointer<RE::NiNode> skeleton(copy ? copy->IsNode() : nullptr);
    // The third-person skeleton loads as plain nodes. The actor's own is a bone tree that PlayerCharacter::Load3D makes
    // from the node its body part data names as the root, swapped in under the same parent: the shadow's graph writes
    // the same kind of bones as the actor's.
    const auto* root = parts ? parts->partArray[std::to_underlying(RE::BGSBodyPartDefs::LIMB_ENUM::kRoot)] : nullptr;
    if (skeleton && root && !RE::BSUtilities::GetFlattenedBoneTree(skeleton.get()))
        if (auto* limbs = skeleton->GetObjectByName(root->nodeName); limbs && limbs != skeleton.get() && limbs->IsNode()) flatten(limbs->IsNode());
    return skeleton;
}

// No lock: only Build reads it, on the game thread.
const RE::NiPointer<RE::NiNode>& ThirdPersonTemplate(const char* path)
{
    static std::unordered_map<std::string, RE::NiPointer<RE::NiNode>> templates;
    auto& model = templates[path];
    if (!model) model = ReadSkeleton(path);
    return model;
}

const char* SkeletonPath(RE::Actor& actor, std::uint32_t index)
{
    if (index == 1) return RE::PowerArmor::ActorInPowerArmor(actor) ? kFirstPersonPowerArmor : kFirstPersonSkeleton;
    const auto* race = actor.GetVisualsRace();
    const auto* path = race ? race->skeletonModel[actor.GetSex() == RE::SEX::kFemale ? 1 : 0].GetModel() : nullptr;
    return path && *path ? path : kThirdPersonSkeleton;
}

// Both arms' bones, collarbones down (the left one for an "_l" clip's own left arm), and the anchor of the view's frame.
bool Bones(View& view, bool firstPerson)
{
    const RE::BSFixedString anchor(firstPerson ? "Camera" : "Chest"), collar("RArm_Collarbone"), leftCollar("LArm_Collarbone");
    auto names = std::make_shared<std::vector<std::string>>();
    view.tree = RE::BSUtilities::GetFlattenedBoneTree(view.skeleton.get());
    if (auto* tree = view.tree) {
        const auto find = [&](const RE::BSFixedString& name) {
            const auto found = tree->boneMap.find(name);
            return found == tree->boneMap.end() ? -1 : found->second;
        };
        view.anchorBone = find(anchor);
        const auto root = find(collar), leftRoot = find(leftCollar);
        if (view.anchorBone < 0 || root < 0) return false;
        std::vector<bool> inside(static_cast<std::size_t>(tree->boneCount));
        for (std::int32_t index = 0; index < tree->boneCount; ++index) {
            const auto parent = tree->bone[index].parent;
            inside[index] = index == root || index == leftRoot || (parent >= 0 && parent < index && inside[parent]);
            if (!inside[index]) continue;
            view.bones.push_back(index);
            names->emplace_back(tree->bone[index].name.c_str());
        }
    } else {
        view.anchor = view.skeleton->GetObjectByName(anchor);
        auto* root = view.skeleton->GetObjectByName(collar);
        if (!view.anchor || !root) return false;
        const auto collect = [&](auto&& self, RE::NiAVObject& node) -> void {
            view.nodes.push_back(&node);
            names->emplace_back(node.name.c_str());
            if (auto* inner = node.IsNode())
                for (auto& child : inner->children)
                    if (child) self(self, *child);
        };
        collect(collect, *root);
        if (auto* left = view.skeleton->GetObjectByName(leftCollar)) collect(collect, *left);
    }
    view.names = std::move(names);
    return true;
}

// The keyword set the engine matches subgraphs against for a weapon (MiddleHighUtil::AddItemToTargetKeywords): the
// instance's own keywords, else the weapon's.
const RE::BGSKeywordForm* KeywordsOf(const RE::BGSObjectInstance& item)
{
    const RE::BGSKeywordForm* form = static_cast<const RE::TESObjectWEAP*>(item.object);
    if (const auto* data = item.instanceData.get())
        if (const auto* own = data->GetKeywordData()) form = own;
    return form;
}

std::shared_ptr<Shadow> Build(RE::Actor& actor, const RE::BGSObjectInstance& left)
{
    static REL::Relocation<bool (*)(Holder*, const ProjectList*)> create{ ids::CreateAnimationGraphManagers };
    static REL::Relocation<bool (*)(Holder*, const RE::BSScrapArray<RE::NiAVObject*>*, bool)> target{ ids::SetAnimationGraphTargetsEach };
    using Request = bool (*)(RE::Actor*, Manager*, const std::uint32_t*, const Keywords*, const std::int32_t*, SmallArray*, SmallArray*);
    static REL::Relocation<Request> request{ ids::RequestAnimationSubGraph };
    const auto id = actor.GetFormID();
    ProjectList projects;
    // Third person, then the player's first person: the actor's own manager has one graph for each.
    if (!actor.PopulateGraphProjectsToLoad(actor.Get3D(false), projects.Engine()) || !projects.count || projects.count > 2) {
        spdlog::warn("shadow: {:08X} has {} graph projects", id, projects.count);
        return {};
    }
    const auto owners = ManagerOf(*HolderOf(actor));
    if (!owners || owners->graph.size() != projects.count) {
        spdlog::warn("shadow: {:08X}'s manager has {} graphs for {} projects", id, owners ? owners->graph.size() : 0, projects.count);
        return {};
    }
    auto shadow = std::make_shared<Shadow>();
    shadow->actor = id;
    shadow->owner = actor.GetHandle();
    shadow->key = HolderOf(actor);
    shadow->ownerManager.store(owners.get(), std::memory_order_relaxed);
    shadow->weapon = left.object;
    shadow->instance = left.instanceData.get();
    shadow->viewCount = projects.count;
    if (const auto* weapon = left.object->As<RE::TESObjectWEAP>()) {
        const auto* data = left.instanceData ? static_cast<const RE::TESObjectWEAP::InstanceData*>(left.instanceData.get()) : &weapon->weaponData;
        const auto type = data->type.get();
        shadow->melee = type != RE::WEAPON_TYPE::kGun;
        // The Lightsaber is automatic but plays ordinary sword clips. The Ripper's looping attack has its own graph.
        constexpr std::uint32_t kAnims1hmWeapon = 0x023465, kAnims2hmWeapon = 0x0A7C45, kAnimsRipper = 0x11FB88;
        const auto* keywords = KeywordsOf(left);
        const bool sword = keywords->HasKeywordID(kAnims1hmWeapon) || keywords->HasKeywordID(kAnims2hmWeapon);
        shadow->swings = type >= RE::WEAPON_TYPE::kOneHandSword && type <= RE::WEAPON_TYPE::kTwoHandAxe &&
                         SwingClips(data->flags.any(RE::WEAPON_FLAGS::kAutomatic), sword, keywords->HasKeywordID(kAnimsRipper));
        shadow->speed = data->speed > 0 ? data->speed : 1.0F;
        shadow->reloadSpeed = data->reloadSpeed > 0 ? data->reloadSpeed : 1.0F;
    }
    RE::BSScrapArray<RE::NiAVObject*> skeletons;
    for (std::uint32_t index = 0; index < shadow->viewCount; ++index) {
        auto& view = shadow->views[index];
        const auto* path = SkeletonPath(actor, index);
        const auto* race = actor.GetVisualsRace();
        const auto& model = index == 0 ? ThirdPersonTemplate(path) : (std::string_view(path) == kFirstPersonPowerArmor ? powerArmorTemplate : firstPersonTemplate);
        view.skeleton = CopySkeleton(model, race ? race->bodyPartData : nullptr);
        if (!view.skeleton || !Bones(view, index == 1)) {
            spdlog::warn("shadow: {:08X} {} person: no skeleton with a right arm and anchor from {}", id, kViews[index], path);
            return {};
        }
        skeletons.push_back(view.skeleton.get());
    }
    if (!create(shadow->holder.Base(), &projects) || !shadow->holder.manager || shadow->holder.manager->graph.size() != shadow->viewCount) {
        spdlog::warn("shadow: {:08X}: no graphs from {}", id, projects[0]);
        return {};
    }
    if (!target(shadow->holder.Base(), &skeletons, true)) {
        spdlog::warn("shadow: {:08X}: the graphs did not take the skeletons", id);
        return {};
    }
    auto& manager = *shadow->holder.manager;
    for (std::uint32_t index = 0; index < shadow->viewCount; ++index) {
        if (At<RE::NiAVObject*>(Graph(manager, index), kSkeletonRoot) != shadow->views[index].skeleton.get()) {
            spdlog::error("shadow: BShkbAnimationGraph is not laid out as expected; no shadow");
            return {};
        }
        shadow->graphs[index] = Graph(manager, index);
    }
    originalActivate(&manager, ViewOf(*owners));
    Keywords keywords;
    keywords.push_back(KeywordsOf(left));
    const bool requested = request(&actor, &manager, &kWeaponRole, &keywords, &kPriority, &shadow->handles, &shadow->ids);
    // The request also counts the subgraph's idle roots into the actor's process, newest first in the actor's own idle
    // picks: with the weapons away the draw found the left weapon's root first and never started, so an attack press
    // drew nothing until the shadow went (after a dialogue). The shadow plays no idles: they go back
    // at once.
    static REL::Relocation<bool (*)(RE::AIProcess*, const std::uint64_t*)> unroot{ ids::RemoveSubGraphIdleRoot };
    if (auto* process = actor.currentProcess)
        for (std::uint32_t i = 0; i < shadow->ids.size; ++i) unroot(process, shadow->ids.data() + i);
    std::string views;
    for (std::uint32_t index = 0; index < shadow->viewCount; ++index)
        views += std::format(" | {} person: {} on {} ({}, {} arm bones)", kViews[index], projects[index], SkeletonPath(actor, index),
            shadow->views[index].tree ? "bone tree" : "nodes", shadow->views[index].names->size());
    spdlog::info("shadow: {:08X} holds {:08X}: subgraph {} ({} handles){}", id, left.object->GetFormID(), requested ? "requested" : "refused",
        shadow->handles.size, views);
    if (!requested || !shadow->handles.size) return {};
    shadow->sink.actor = id;
    shadow->sink.sounds.engine.owner = shadow->owner;
    for (std::uint32_t index = 0; index < shadow->viewCount; ++index) Events(Graph(manager, index)).RegisterSink(&shadow->sink);
    return shadow;
}

template <class Match>
std::shared_ptr<Shadow> Find(Match&& match)
{
    if (!tableSize.load(std::memory_order_relaxed)) return {};
    std::shared_lock guard(tableLock);
    for (const auto& shadow : table)
        if (match(*shadow)) return shadow;
    return {};
}

std::shared_ptr<Shadow> OfActor(std::uint32_t actor)
{
    return Find([&](const Shadow& shadow) { return shadow.actor == actor; });
}

// The character graph moves a gun's parts (WeaponBolt, WeaponMagazine...) as bones of its own skeleton, found by name
// when it is bound: the shadow's skeleton has no gun, so they went nowhere (or to a bone tree's spare bone). They go to
// the left 3D's parts.
void MapParts(Shadow& shadow, std::uint32_t index, RE::NiAVObject& clone)
{
    auto& view = shadow.views[index];
    const void* graph = Graph(*shadow.holder.manager, index);
    const auto mapping = Mapping(graph);
    const auto names = BoneNames(graph);
    if (names.size() != mapping.size()) {
        spdlog::warn("shadow: {:08X} {} person: {} skeleton bones for {} mapped ones; the left gun's parts stay still", shadow.actor, kViews[index],
            names.size(), mapping.size());
        return;
    }
    std::string mapped;
    std::uint32_t bound = 0, agree = 0;
    for (std::uint32_t i = 0; i < mapping.size(); ++i) {
        if (const auto& entry = mapping[i]; entry.object) {
            const auto* tree = entry.bone >= 0 ? static_cast<const RE::BSFlattenedBoneTree*>(entry.object.get()) : nullptr;
            const auto* name = !tree ? entry.object->name.c_str() : entry.bone < tree->boneCount ? tree->bone[entry.bone].name.c_str() : nullptr;
            ++bound;
            agree += name && SameName(name, names[i]);
        }
        if (!names[i].starts_with("Weapon")) continue;
        auto* node = clone.GetObjectByName(RE::BSFixedString(std::format("{}:Left", names[i]).c_str()));
        if (!node) continue;
        view.parts.emplace_back(i, mapping[i]);
        mapping[i].object.reset(node);
        mapping[i].bone = -1;
        mapped += std::format(" {}{}", names[i], view.parts.back().second.object ? "(was bound)" : "");
    }
    spdlog::info("shadow: {:08X} {} person: {} of {} bound bones carry their skeleton bone's name; the left gun's parts on the shadow:{}", shadow.actor,
        kViews[index], agree, bound, mapped.empty() ? " none" : mapped);
}

// `actor`: given, an adopted graph whose holder the actor's left slot still has goes back to the actor's manager (the
// shadow dropped for good with the gun still out, as Tune 27 0 does).
void DropWeapon(Shadow& shadow, std::uint32_t index, RE::Actor* actor)
{
    static REL::Relocation<bool (*)(Manager*, const ManagerPtr*)> remove{ ids::RemoveDependentManager };
    static REL::Relocation<bool (*)(Manager*, const ManagerPtr*, bool)> add{ ids::AddDependentManager };
    auto& view = shadow.views[index];
    if (view.weapon && view.weapon->manager) {
        remove(shadow.holder.manager.get(), &view.weapon->manager);
        Events(Graph(*view.weapon->manager, 0)).UnregisterSink(&view.weaponSink);
        view.weaponSink.sounds.Silence();
        view.weaponSink.gun.reset();
    }
    view.roundsWord = view.powerWord = -1;
    shadow.muted[index].store(nullptr, std::memory_order_relaxed);
    if (view.adopted) {
        remove(shadow.holder.manager.get(), &view.adopted);
        const auto* biped = actor ? actor->GetBiped(index == 1).get() : nullptr;
        const auto owners = actor ? ManagerOf(*HolderOf(*actor)) : ManagerPtr{};
        if (owners && biped && biped->object[kLeftSlot].objectGraphManager.get() == view.adoptedHolder.get()) add(owners.get(), &view.adopted, true);
    }
    view.weapon.reset();
    view.adopted.reset();
    view.adoptedHolder.reset();
    view.weaponOn = nullptr;
    const auto mapping = Mapping(Graph(*shadow.holder.manager, index));
    for (const auto& [i, was] : view.parts)
        if (i < mapping.size()) mapping[i] = was;
    view.parts.clear();
}

// Game thread, the shadow out of the table.
void Release(Shadow& shadow)
{
    static REL::Relocation<void (*)(const ManagerPtr*, SmallArray*)> release{ ids::ReleaseSubGraph };
    // activateLock too: OnEvent forwards into the manager reset below from the actor's own threads.
    std::scoped_lock guard(shadow.stepLock, shadow.activateLock);
    shadow.released = true;
    const auto ref = shadow.owner.get();
    auto* actor = ref && ref->IsActor() ? static_cast<RE::Actor*>(ref.get()) : nullptr;
    for (std::uint32_t index = 0; index < shadow.viewCount; ++index) DropWeapon(shadow, index, actor);
    if (shadow.handles.size) release(&shadow.holder.manager, &shadow.handles);
    if (shadow.holder.manager)
        for (std::uint32_t index = 0; index < shadow.viewCount; ++index) {
            fusionframework::clipswap::Set(Graph(*shadow.holder.manager, index), {});
            Events(Graph(*shadow.holder.manager, index)).UnregisterSink(&shadow.sink);
        }
    shadow.sink.sounds.Silence();
    shadow.holder.manager.reset();
}

void Remove(std::uint32_t actor)
{
    std::shared_ptr<Shadow> gone;
    {
        std::unique_lock guard(tableLock);
        const auto found = std::ranges::find_if(table, [&](const auto& shadow) { return shadow->actor == actor; });
        if (found == table.end()) return;
        gone = *found;
        table.erase(found);
        tableSize.store(table.size(), std::memory_order_relaxed);
    }
    Release(*gone);
    spdlog::info("shadow: {:08X} dropped", actor);
}

void SendTo(Manager* manager, std::span<const std::string_view> events)
{
    for (const auto event : events) originalEvent(manager, RE::BSFixedString(std::string(event).c_str()));
}

std::span<const std::string_view> EquipEvents(const Shadow& shadow)
{
    if (shadow.melee) return kMeleeEquipEvents;
    return kEquipEvents;
}

// The equip, sent to the active graph. A converted weapon's animations know the draw by a name of their own
// ("<weapon graph>_weapEquip") and none of `events`: the left .50 Cal stood in its rest pose until the actor's next draw
// (in game). Every such name goes out; only the weapon's own graph has a use for its one.
void SendEquip(Manager* manager, std::span<const std::string_view> events)
{
    SendTo(manager, events);
    const void* graph = Graph(*manager, manager->activeGraph);
    const auto* project = graph ? At<const std::byte*>(graph, kProjectData) : nullptr;
    if (!project) return;
    for (const auto& [name, id] : *reinterpret_cast<const VariableNames*>(project + kEventNames)) {
        const std::string_view text = name.c_str() ? name.c_str() : "";
        constexpr std::string_view ending = "_weapEquip";
        if (text.size() > ending.size() && SameName(text.substr(text.size() - ending.size()), ending)) originalEvent(manager, name);
    }
}

// Events reach the active graph only. The shadow turns to the actor's view before the first event of that view (the
// engine sends the third-person stance right after its switch), and the graph it turns to gets the equip it never had,
// the instant one:
// in third person after first it stood in its rest pose, then held the gun up while the actor's hung relaxed (in game;
// an NPC's only graph moved). The caller holds activateLock.
void Activate(Shadow& shadow, std::uint32_t index)
{
    auto* manager = shadow.holder.manager.get();
    if (!manager || index >= shadow.viewCount || manager->activeGraph == index || !originalActivate(manager, index)) return;
    const auto* actor = RE::TESForm::GetFormByID<RE::Actor>(shadow.actor);
    if (actor && actor->weaponState >= RE::WEAPON_STATE::kDrawing) SendEquip(manager, kInstantEquipEvents);
}

// The subgraph is in: which of the actor's variables each view takes; its bones are published from the next step on.
void Ready(Shadow& shadow)
{
    for (std::uint32_t index = 0; index < shadow.viewCount; ++index) {
        auto& view = shadow.views[index];
        const void* graph = Graph(*shadow.holder.manager, index);
        const auto* project = graph ? At<const std::byte*>(graph, kProjectData) : nullptr;
        if (!project) continue;
        const auto& names = *reinterpret_cast<const VariableNames*>(project + kVariableNames);
        std::size_t kept = 0;
        for (const auto& [name, word] : names) {
            const std::string_view text = name.c_str() ? name.c_str() : "";
            if (SameName(text, "weaponSpeedMult")) view.speedWord = word;
            else if (SameName(text, "reloadSpeedMult")) view.reloadWord = word;
            if (Listed(kOwnVariables, text)) ++kept;
            else view.copied.push_back(word);
        }
        std::scoped_lock guard(shadow.publishLock);
        view.generation = ++generations;
        view.places.clear();
        spdlog::info("shadow: {:08X} {} person: subgraph in; {} variables copied every frame, {} its own", shadow.actor, kViews[index], view.copied.size(), kept);
    }
    for (std::uint32_t index = 0; index < shadow.viewCount; ++index)
        if (!fusionframework::clipswap::Set(Graph(*shadow.holder.manager, index), kLeftSuffix))
            spdlog::warn("shadow: {:08X}: FusionFramework plays no clip twins; no \"_l\" clips", shadow.actor);
    SendEquip(shadow.holder.manager.get(), EquipEvents(shadow));
    shadow.loaded.store(true, std::memory_order_release);
}

// The renames that let the left weapon's graph find the left 3D's parts (`own` false) and keep every other graph off
// them (true): Weapon* nodes below the 3D's root get ":Left" behind their names, as OwnNames (DualWield.cpp) does.
void Rename(RE::NiAVObject& node, bool own)
{
    constexpr std::string_view suffix = ":Left";
    auto* inner = node.IsNode();
    if (!inner) return;
    for (auto& child : inner->children) {
        if (!child) continue;
        const std::string_view name = child->name.c_str() ? child->name.c_str() : "";
        if (name.starts_with("Weapon")) {
            if (own && !name.ends_with(suffix)) child->name = RE::BSFixedString(std::format("{}{}", name, suffix).c_str());
            else if (!own && name.ends_with(suffix)) child->name = RE::BSFixedString(std::string(name.substr(0, name.size() - suffix.size())).c_str());
        }
        Rename(*child, own);
    }
}

void FindMeter(View& view, const void* graph)
{
    const auto* project = graph ? At<const std::byte*>(graph, kProjectData) : nullptr;
    if (!project) return;
    for (const auto& [name, word] : *reinterpret_cast<const VariableNames*>(project + kVariableNames)) {
        const std::string_view text = name.c_str() ? name.c_str() : "";
        if (SameName(text, "iWeaponCharge")) view.roundsWord = word;
        else if (SameName(text, "fWeaponPower")) view.powerWord = word;
    }
}

// The left weapon's graph follows the shadow of its view and moves the left 3D alone: the engine's own (biped object
// 29) when it is bound inside the left 3D, moved from the actor's dependents to the shadow's; else one of ours from the
// weapon's graph project (BSBehaviorGraphExtraData), bound to the left 3D. Game thread. Ours loads synchronously, so
// it is built before the step lock is taken: under the lock the actor's animation update waited on the load.
void BindWeapon(RE::Actor& actor, Shadow& shadow)
{
    static REL::Relocation<bool (*)(Holder*, const char*)> create{ ids::CreateAnimationGraphManager };
    static REL::Relocation<bool (*)(Holder*, RE::NiAVObject*, bool)> target{ ids::SetAnimationGraphTargets };
    static REL::Relocation<bool (*)(Manager*, const ManagerPtr*, bool)> add{ ids::AddDependentManager };
    static REL::Relocation<bool (*)(Manager*, const ManagerPtr*)> remove{ ids::RemoveDependentManager };
    for (std::uint32_t index = 0; index < shadow.viewCount; ++index) {
        auto& view = shadow.views[index];
        const auto& biped = actor.GetBiped(index == 1);
        auto* object = biped ? &biped->object[kLeftSlot] : nullptr;
        auto* clone = object ? object->partClone.get() : nullptr;
        // Only this thread writes weaponOn and weaponTried.
        if (clone == view.weaponOn && (view.weaponTried || !clone)) continue;
        RE::BSTSmartPointer<RE::WeaponAnimationGraphManagerHolder> engineHolder;
        ManagerPtr engine;
        bool inside = false;
        std::unique_ptr<SimpleHolder> own;
        std::string path;
        bool bound = false;
        if (clone) {
            engineHolder = object->objectGraphManager;
            if (engineHolder) engine = ManagerOf(*reinterpret_cast<Holder*>(engineHolder.get()));
            const void* engineGraph = engine ? Graph(*engine, engine->activeGraph) : nullptr;
            spdlog::info("shadow: {:08X} {} person: the engine's left weapon graph: {}", shadow.actor, kViews[index], DescribeGraph(engineGraph, clone));
            // A right weapon graph bound above the left 3D can find the left weapon's NIF sequences too.
            if (const auto& right = biped->object[41].objectGraphManager) {
                const auto rightManager = ManagerOf(*reinterpret_cast<Holder*>(right.get()));
                const void* rightGraph = rightManager ? Graph(*rightManager, rightManager->activeGraph) : nullptr;
                const auto* rightRoot = rightGraph ? At<RE::NiAVObject*>(rightGraph, kSkeletonRoot) : nullptr;
                spdlog::info("shadow: {:08X} {} person: the right weapon graph: {}; the left 3D under its root: {}", shadow.actor, kViews[index],
                    DescribeGraph(rightGraph, clone), Under(clone, rightRoot));
            }
            const auto* mapping = engineGraph ? At<const std::byte*>(engineGraph, kBoneMapping) : nullptr;
            const auto mapped = engineGraph ? At<std::uint32_t>(engineGraph, kBoneMapping + 0x10) : 0;
            for (std::uint32_t i = 0; mapping && i < mapped && !inside; ++i)
                inside = At<std::int32_t>(mapping, i * 16 + 8) < 0 && Under(At<RE::NiAVObject*>(mapping, i * 16), clone);
            // An FX graph (NIF sequences, no bones) bound to the left 3D is adopted too: a second graph bound to the same
            // sequences crashed binding them (a Darksaber's ShishkebabFX) or updating them.
            if (!inside && engineGraph) inside = Under(At<RE::NiAVObject*>(engineGraph, kSkeletonRoot), clone);
            const auto* extra = inside ? nullptr : clone->GetExtraData(RE::BSFixedString("BGED"));
            const char* named = extra ? reinterpret_cast<const RE::BSFixedString*>(reinterpret_cast<const std::byte*>(extra) + kGraphPath)->c_str() : nullptr;
            if (named) path = named;
            if (!path.empty()) {
                own = std::make_unique<SimpleHolder>();
                if (!create(own->Base(), path.c_str()) || !own->manager) {
                    spdlog::warn("shadow: {:08X} {} person: no graph from {}", shadow.actor, kViews[index], path);
                    own.reset();
                } else {
                    // The graph finds the parts by name and keeps the nodes it found; then the names go back to ones no
                    // other graph finds.
                    Rename(*clone, false);
                    bound = target(own->Base(), clone, true);
                    Rename(*clone, true);
                }
            } else if (!inside) {
                spdlog::info("shadow: {:08X} {} person: the left 3D names no graph; its parts stay still", shadow.actor, kViews[index]);
            }
        }
        std::scoped_lock guard(shadow.stepLock);
        if (shadow.released) return;
        DropWeapon(shadow, index, &actor);
        view.weaponTried = clone != nullptr;
        view.weaponOn = clone;
        if (!clone) continue;
        MapParts(shadow, index, *clone);
        if (inside) {
            const bool off = remove(shadow.ownerManager.load(std::memory_order_relaxed), &engine);
            const bool on = add(shadow.holder.manager.get(), &engine, true);
            view.adopted = engine;
            view.adoptedHolder = engineHolder;
            FindMeter(view, Graph(*engine, engine->activeGraph));
            spdlog::info("shadow: {:08X} {} person: adopted it (off the actor's {}, onto the shadow's {})", shadow.actor, kViews[index], off, on);
        } else if (own) {
            const bool on = add(shadow.holder.manager.get(), &own->manager, true);
            spdlog::info("shadow: {:08X} {} person: own left weapon graph from {} (bound {}, the shadow's {}): {}", shadow.actor, kViews[index], path, bound, on,
                DescribeGraph(Graph(*own->manager, 0), clone));
            // The engine's, on the left 3D too, plays the actor's events, the right gun's shots: they heated a left
            // minigun's barrels. Kept aside like an adopted one, off every manager, and not updated either: both move the
            // same sequences of the left 3D, and its idle state put a Gauss rifle's charge display back every frame.
            if (engine && remove(shadow.ownerManager.load(std::memory_order_relaxed), &engine)) {
                view.adopted = engine;
                view.adoptedHolder = engineHolder;
                shadow.muted[index].store(reinterpret_cast<const Holder*>(engineHolder.get()), std::memory_order_relaxed);
            }
            view.weapon = std::move(own);
            view.weaponSink.sounds.engine.owner = shadow.owner;
            view.weaponSink.gun.reset(clone);
            Events(Graph(*view.weapon->manager, 0)).RegisterSink(&view.weaponSink);
            FindMeter(view, Graph(*view.weapon->manager, 0));
        }
    }
}

void SendAll(const RE::Actor& actor, std::span<const std::string_view> events)
{
    const auto shadow = OfActor(actor.GetFormID());
    if (!shadow || !shadow->loaded.load(std::memory_order_acquire)) return;
    std::scoped_lock guard(shadow->activateLock);
    if (shadow->released || !shadow->holder.manager) return;
    SendTo(shadow->holder.manager.get(), events);
    if (logEvents.load(std::memory_order_relaxed)) spdlog::info("graph: '{}' to {:08X}'s shadow", events.front(), actor.GetFormID());
}

Transform FrameOf(const View& view, bool firstPerson)
{
    auto frame = pose::From(view.tree ? view.tree->bone[view.anchorBone].world : view.anchor->world);
    if (firstPerson) return frame;
    const auto root = pose::From(view.tree ? view.tree->world : view.skeleton->world);
    for (std::size_t r = 0; r < 3; ++r) std::copy_n(root.rotate[r], 3, frame.rotate[r]);
    frame.scale = root.scale;
    return frame;
}

// Step only: LeftArmOf the clips the shadow plays in view `index`.
LeftArm ShownArm(Shadow& shadow, const std::vector<fusionframework::clipswap::Clip>& playing, std::uint32_t index)
{
    std::vector<HandClip> clips;
    const fusionframework::clipswap::Clip* action{};
    for (const auto& clip : playing) {
        const auto* binding = At<const void*>(clip.generator, kClipBinding);
        const bool additive = binding && At<std::int8_t>(binding, kBlendHint) != 0;
        clips.push_back({ ActionOfClip(clip.stem), clip.twin, additive, clip.localTime });
        if (!additive && clips.back().action != Action::kNone) action = &clip;
    }
    // A pair's clip can be put back by a step (LockedTime); a restart goes back further.
    const float time = action ? action->localTime : 0.0F;
    if (!action || action->generator != shadow.actionClip || time < shadow.actionTime - 0.1F) shadow.sink.actionOver.store(false, std::memory_order_relaxed);
    shadow.actionClip = action ? action->generator : nullptr;
    shadow.actionTime = time;
    const bool over = shadow.sink.actionOver.load(std::memory_order_relaxed);
    const auto shown = LeftArmOf(clips, over);
    const bool attacking = action && !over && ActionOfClip(action->stem) == Action::kMelee;
    shadow.attacking.store(attacking, std::memory_order_relaxed);
    shadow.swinging.store(attacking && !shadow.sink.nextSwing.load(std::memory_order_relaxed), std::memory_order_relaxed);
    const auto note = [&](const std::string& stem, std::string_view what) {
        if (shadow.logged.insert(std::format("{}{}", index, stem)).second)
            spdlog::info("shadow: {:08X} {} person: '{}' {}", shadow.actor, kViews[index], stem, what);
    };
    if (shown == LeftArm::kOwn && action && !over) note(action->stem, "plays its \"_l\" clip on the left arm");
    const auto rest = [](const HandClip& clip) { return !clip.additive && clip.action == Action::kNone; };
    if (shown != LeftArm::kOwn && (!action || over) && std::ranges::any_of(clips, [&](const HandClip& clip) { return rest(clip) && clip.twin; }))
        for (std::size_t i = 0; i < clips.size(); ++i)
            if (rest(clips[i]) && !clips[i].twin) note(playing[i].stem, "has no \"_l\" clip: at rest the left arm mirrors the right one while it plays");
    return shown;
}

std::atomic<std::int64_t> traceEnd{};

// Test aid (Trace): last frame's real hands and this step's shadow hand, from the view's anchor, and the left gun's parts.
void TraceStep(const Shadow& shadow, const View& view, std::uint32_t index, const Holder& owner)
{
    auto* root = const_cast<RE::Actor&>(static_cast<const RE::Actor&>(owner)).Get3D(index == 1);
    const auto* anchor = root ? root->GetObjectByName(RE::BSFixedString(index == 1 ? "Camera" : "Chest")) : nullptr;
    if (!anchor) return;
    const auto frame = pose::From(anchor->world);
    std::string line = std::format("trace: {}:{:08X}", kViews[index], shadow.actor);
    const auto put = [&](std::string_view name, const float* at) { line += std::format(" {} {:.2f} {:.2f} {:.2f}", name, at[0], at[1], at[2]); };
    for (const char* name : { "RArm_Hand", "LArm_Hand" })
        if (const auto* hand = root->GetObjectByName(RE::BSFixedString(name))) put(name, pose::Relative(frame, pose::From(hand->world)).translate);
    if (const auto at = static_cast<std::size_t>(std::ranges::find(*view.names, "RArm_Hand") - view.names->begin()); at < view.places.size())
        put("shadow", view.places[at].translate);
    const auto mapping = Mapping(Graph(*shadow.holder.manager, index));
    for (const auto& [i, was] : view.parts) {
        const auto* part = i < mapping.size() ? mapping[i].object.get() : nullptr;
        const std::string_view name = part && part->name.c_str() ? part->name.c_str() : "";
        if (name.starts_with("WeaponBolt") || name.starts_with("WeaponMagazine:") || name.starts_with("WeaponTrigger"))
            put(name.substr(0, name.find(':')), &part->local.translate.x);
    }
    spdlog::info("{}", line);
}

// After the actor's own graph update, on its thread: the shadow takes the actor's view and variables and the same step.
void Step(Shadow& shadow, const Holder& owner, const UpdateData& data)
{
    const auto owners = ManagerOf(owner);
    // A new manager (new 3D or race) is not the one the shadow was built on: its words need not match; Follow rebuilds.
    if (!owners || owners.get() != shadow.ownerManager.load(std::memory_order_relaxed)) return;
    if (!shadow.loaded.load(std::memory_order_acquire)) return;
    std::scoped_lock guard(shadow.stepLock);
    if (shadow.released) return;
    auto& manager = *shadow.holder.manager;
    const auto index = owners->activeGraph;
    if (index >= shadow.viewCount || index != ViewOf(*owners)) return;
    {
        std::scoped_lock activating(shadow.activateLock);
        Activate(shadow, index);
    }
    auto& view = shadow.views[index];
    const auto from = Words(Graph(*owners, index));
    const auto to = Words(Graph(manager, index));
    for (const auto word : view.copied)
        if (word >= 0 && static_cast<std::size_t>(word) < from.size() && static_cast<std::size_t>(word) < to.size()) to[word] = from[word];
    if (view.speedWord >= 0 && static_cast<std::size_t>(view.speedWord) < to.size()) to[view.speedWord] = std::bit_cast<std::uint32_t>(shadow.speed);
    if (view.reloadWord >= 0 && static_cast<std::size_t>(view.reloadWord) < to.size()) to[view.reloadWord] = std::bit_cast<std::uint32_t>(shadow.reloadSpeed / shadow.reloadPenalty.load(std::memory_order_relaxed));
    // A pair: the left clip stands where the right one does (both started on one frame; the left one may be slowed by
    // the reload penalty or be shorter).
    const void* real = Graph(*owners, index);
    const void* mine = Graph(manager, index);
    const auto rightClips = fusionframework::clipswap::Playing(real);
    for (const auto& clip : fusionframework::clipswap::Playing(mine)) {
        if (!clip.twin) continue;
        // Each gun on its own reload keeps its own time.
        if (ActionOfClip(clip.stem) == Action::kReload && !shadow.reloadJoined.load(std::memory_order_relaxed)) continue;
        const auto pair = std::ranges::find_if(rightClips, [&](const auto& right) { return right.twin && SameName(right.stem, clip.stem); });
        if (pair != rightClips.end()) fusionframework::clipswap::SetLocalTime(clip.generator, LockedTime(pair->localTime, clip.duration, data.delta));
    }
    if (const auto* weaponManager = view.weapon ? view.weapon->manager.get() : view.adopted.get()) {
        const auto words = Words(Graph(*weaponManager, weaponManager->activeGraph));
        const auto put = [&](std::int32_t word, std::uint32_t value) { if (word >= 0 && static_cast<std::size_t>(word) < words.size()) words[word] = value; };
        put(view.roundsWord, shadow.rounds.load(std::memory_order_relaxed));
        put(view.powerWord, std::bit_cast<std::uint32_t>(shadow.power.load(std::memory_order_relaxed)));
    }
    auto own = data;
    // The actor's post-channel functor is the actor: not the shadow's.
    own.postChannelUpdate = nullptr;
    own.force = true;
    own.visible = true;
    originalUpdate(shadow.holder.Base(), own);
    const auto leftClips = fusionframework::clipswap::Playing(mine);
    const auto shown = ShownArm(shadow, leftClips, index);
    if (view.weapon && view.weapon->manager) originalUpdate(view.weapon->Base(), own);
    RE::NiUpdateData update{};
    view.skeleton->UpdateDownwardPass(update, 0);
    const auto frame = FrameOf(view, index == 1);
    const auto count = view.tree ? view.bones.size() : view.nodes.size();
    std::scoped_lock publish(shadow.publishLock);
    view.shown = shown;
    view.rightTwin = std::ranges::any_of(rightClips, [](const auto& clip) { return clip.twin; });
    view.places.resize(count);
    for (std::size_t bone = 0; bone < count; ++bone)
        view.places[bone] = pose::Relative(frame, pose::From(view.tree ? view.tree->bone[view.bones[bone]].world : view.nodes[bone]->world));
    ++view.updates;
    if (std::chrono::steady_clock::now().time_since_epoch().count() < traceEnd.load(std::memory_order_relaxed)) {
        TraceStep(shadow, view, index, owner);
        std::string clips;
        for (const auto& clip : leftClips) clips += std::format(" L {} {:.2f}/{:.2f}", clip.stem, clip.localTime, clip.duration);
        for (const auto& clip : rightClips) if (clip.twin) clips += std::format(" R {} {:.2f}/{:.2f}", clip.stem, clip.localTime, clip.duration);
        if (!clips.empty()) spdlog::info("trace: {} clips{}", kViews[index], clips);
    }
}

bool OnUpdate(Holder* holder, const UpdateData& data)
{
    const auto mutes = [&](const Shadow& entry) { return std::ranges::any_of(entry.muted, [&](const auto& one) { return one.load(std::memory_order_relaxed) == holder; }); };
    const auto shadow = Find([&](const Shadow& entry) { return entry.key == holder || mutes(entry); });
    if (shadow && shadow->key != holder) return true;
    const bool done = originalUpdate(holder, data);
    if (shadow) Step(*shadow, *holder, data);
    return done;
}

std::uint32_t OnEvent(Manager* manager, const RE::BSFixedString& event)
{
    const auto result = originalEvent(manager, event);
    if (!manager) return result;
    const std::string_view name = event.c_str() ? event.c_str() : "";
    if (logEvents.load(std::memory_order_relaxed)) {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (player && manager == ManagerOf(*HolderOf(*player)).get()) {
            std::scoped_lock guard(seenLock);
            auto found = std::ranges::find_if(seenEvents, [&](const std::string& seen) { return SameName(seen, name); });
            if (found == seenEvents.end()) found = seenEvents.emplace(seenEvents.end(), name);
            spdlog::info("graph: player event #{} '{}' -> {}{}", found - seenEvents.begin(), name, result, RightGunGraphEvent(name) ? " (not the shadow's)" : "");
        }
    }
    const auto shadow = Find([&](const Shadow& entry) { return entry.ownerManager.load(std::memory_order_relaxed) == manager; });
    if (!shadow || !shadow->loaded.load(std::memory_order_acquire) || manager->activeGraph != ViewOf(*manager)) return result;
    // The right hand's own move, unless both hands authored it: then it starts on both graphs, now.
    if (RightGunGraphEvent(name) || (MeleeAttackEvent(name) && (shadow->melee || shadow->rightMelee.load(std::memory_order_relaxed)))) {
        const auto action = Bit(ActionOfEvent(name, shadow->rightMelee.load(std::memory_order_relaxed)));
        if (!(shadow->pairs.load(std::memory_order_relaxed) & action)) return result;
        if (action == Bit(Action::kReload)) {
            if (!shadow->reloadTogether.load(std::memory_order_relaxed)) return result;
            shadow->reloadJoined.store(true, std::memory_order_relaxed);
            shadow->sink.reloaded.store(false, std::memory_order_relaxed);
        }
        if (!(shadow->joined.fetch_or(action, std::memory_order_relaxed) & action)) spdlog::info("pair: {:08X} '{}' starts on both hands", shadow->actor, name);
    }
    // Release resets the manager under this lock; the table entry found above may already be on its way out.
    std::scoped_lock guard(shadow->activateLock);
    if (shadow->released || !shadow->holder.manager) return result;
    Activate(*shadow, manager->activeGraph);
    originalEvent(shadow->holder.manager.get(), event);
    return result;
}


RE::BSEventNotifyControl OnOutput(Manager* manager, const RE::BSAnimationGraphEvent& event, RE::BSTEventSource<RE::BSAnimationGraphEvent>* source)
{
    if (logEvents.load(std::memory_order_relaxed) && manager == playerManager.load()) spdlog::info("graph: player sent '{}'", event.tag.c_str() ? event.tag.c_str() : "");
    if (const int inHand = ItemInHandEvent(event.tag.c_str() ? event.tag.c_str() : "")) {
        std::scoped_lock guard(activationLock);
        std::erase_if(activations, [&](const auto& entry) { return entry.first == manager; });
        if (inHand > 0) activations.emplace_back(manager, std::chrono::steady_clock::now());
    }
    return originalOutput(manager, event, source);
}

using TargetFn = void (*)(void*, const void*, std::int32_t, bool*, void*, void*);
using ToCharacterFn = void (*)(void*, const void*, void*);
TargetFn originalTarget{};
ToCharacterFn originalToCharacter{};

// The third-person graph aims the upper body at BSDirectAtModifier's target: GetTargetInfoImpl takes it in world space
// from the graph's holder reference (the player's look pitch, an NPC's look-at target), and
// TransformTargetLocationToCharacterWorldSpaceImpl, called right after, moves it into the character's space by that
// reference's transform. The shadow's graphs have no reference: with none the left gun stayed level while the right
// one aimed at the sky, and with it standing in for the first call only, the world-space point went untransformed and
// the left gun pointed straight up while the right one aimed at the floor. For a shadow's graph its
// actor stands in, for each of the two calls. No lock: a shadow's graph runs these only inside Step, under the step
// lock Release takes, and Remove takes the shadow out of the table before Release, so a freed graph's address matches
// no entry.
template <class Call>
void AsActor(const void* context, Call&& call)
{
    const void* behavior = context ? At<const void*>(context, kContextRootBehavior) : nullptr;
    if (!behavior && context)
        if (const auto* character = At<const void*>(context, kContextCharacter)) behavior = At<const void*>(character, kCharacterBehavior);
    auto* graph = behavior ? At<std::byte*>(behavior, kBehaviorGraphOwner) : nullptr;
    auto** reference = graph ? reinterpret_cast<RE::TESObjectREFR**>(graph + kHolderReference) : nullptr;
    const auto shadow = reference && !*reference ? Find([&](const Shadow& entry) { return entry.graphs[0] == graph || entry.graphs[1] == graph; })
                                                 : nullptr;
    const auto actor = shadow ? shadow->owner.get() : nullptr;
    if (actor) *reference = actor.get();
    call();
    if (actor) *reference = nullptr;
}

void OnDirectAtTarget(void* self, const void* context, std::int32_t kind, bool* hasTarget, void* location, void* transform)
{
    AsActor(context, [&] { originalTarget(self, context, kind, hasTarget, location, transform); });
}

void OnDirectAtToCharacter(void* self, const void* context, void* location)
{
    AsActor(context, [&] { originalToCharacter(self, context, location); });
}

// The actor's own graphs that play "_r" twins (game thread): registered while its left hand holds a weapon, for the
// manager they belong to. A new 3D or race brings a new manager: the old graphs leave the registry (by address only).
struct RightGraphs {
    const Manager* manager{};
    std::vector<const void*> graphs;
};
std::unordered_map<std::uint32_t, RightGraphs> rightTwins;

void ForgetRightTwins(std::uint32_t actor)
{
    const auto found = rightTwins.find(actor);
    if (found == rightTwins.end()) return;
    for (const auto* graph : found->second.graphs) fusionframework::clipswap::Set(graph, {});
    rightTwins.erase(found);
}

void RightTwins(RE::Actor& actor, bool on)
{
    const auto owners = on ? ManagerOf(*HolderOf(actor)) : ManagerPtr{};
    const auto found = rightTwins.find(actor.GetFormID());
    if (found != rightTwins.end() && found->second.manager == owners.get()) return;
    ForgetRightTwins(actor.GetFormID());
    if (!owners) return;
    auto& entry = rightTwins[actor.GetFormID()];
    entry.manager = owners.get();
    for (std::uint32_t index = 0; index < owners->graph.size(); ++index) {
        const void* graph = Graph(*owners, index);
        if (fusionframework::clipswap::Set(graph, kRightSuffix, kRightRequired)) entry.graphs.push_back(graph);
    }
}

// Which of the actions both hands authored, in the view the actor's manager has active. Game thread.
void LookAtTwins(RE::Actor& actor, Shadow& shadow)
{
    const auto now = std::chrono::steady_clock::now();
    if (!shadow.loaded.load(std::memory_order_acquire) || now < shadow.twinsAt) return;
    shadow.twinsAt = now + kTwinsEvery;
    const auto owners = ManagerOf(*HolderOf(actor));
    if (!owners || owners.get() != shadow.ownerManager.load(std::memory_order_relaxed)) return;
    const auto index = ViewOf(*owners);
    if (index >= shadow.viewCount) return;
    const auto left = fusionframework::clipswap::Twins(Graph(*shadow.holder.manager, index));
    const auto right = fusionframework::clipswap::Twins(Graph(*owners, index));
    std::uint32_t actions = 0;
    for (const auto& stem : left) actions |= Bit(ActionOfClip(stem));
    auto pairs = PairedActions(left, right);
    if (!shadow.pairsFire.load(std::memory_order_relaxed)) pairs &= ~Bit(Action::kFire);
    if (std::exchange(shadow.leftActions, actions) != actions || shadow.pairs.exchange(pairs, std::memory_order_relaxed) != pairs)
        spdlog::info("shadow: {:08X} {} person: {} \"_l\" and {} \"_r\" twins; left actions {:#x}, paired {:#x}", shadow.actor, kViews[index], left.size(),
            right.size(), actions, pairs);
}

}  // namespace

bool Install()
{
    // The cached first-person skeleton later carries the player's equipment. Cloning it then rebinds
    // the live blade sequences to empty blend arrays, so take clean templates before the player loads, read outside the
    // cache: a demand this early would hand the player our plain-node root and crash the light update.
    firstPersonTemplate = CopySkeleton(ReadSkeleton(kFirstPersonSkeleton), nullptr);
    powerArmorTemplate = CopySkeleton(ReadSkeleton(kFirstPersonPowerArmor), nullptr);
    const fusionframework::hooks::Hook hooks[]{ { ids::UpdateAnimationGraphManager, reinterpret_cast<void*>(&OnUpdate), reinterpret_cast<void**>(&originalUpdate) },
        { ids::ProcessGraphEvent, reinterpret_cast<void*>(&OnEvent), reinterpret_cast<void**>(&originalEvent) },
        { ids::GraphOutput, reinterpret_cast<void*>(&OnOutput), reinterpret_cast<void**>(&originalOutput) },
        { ids::SetActiveGraph, reinterpret_cast<void*>(&OnActivate), reinterpret_cast<void**>(&originalActivate) } };
    if (!fusionframework::hooks::Install(hooks, "left weapon animation")) return false;
    REL::Relocation<std::uintptr_t> directAt{ ids::DirectAtInterfaceVtable };
    originalTarget = reinterpret_cast<TargetFn>(directAt.write_vfunc(1, &OnDirectAtTarget));
    originalToCharacter = reinterpret_cast<ToCharacterFn>(directAt.write_vfunc(2, &OnDirectAtToCharacter));
    return true;
}

void Follow(RE::Actor& actor, const RE::BGSObjectInstance& left, bool on, bool rightMelee, bool pairsFire)
{
    static REL::Relocation<bool (*)(const ManagerPtr*, const SmallArray*, const std::int32_t*)> loaded{ ids::IsAnimationSubGraphLoaded };
    const auto id = actor.GetFormID();
    on = on && originalUpdate && enabled.load(std::memory_order_relaxed) && left.object && left.object->Is(RE::ENUM_FORM_ID::kWEAP);
    RightTwins(actor, on);
    auto shadow = OfActor(id);
    // A new 3D or race gives the actor a new manager, which the shadow's subgraph request never saw.
    const bool stale = shadow && (shadow->weapon != left.object || shadow->instance != left.instanceData.get() ||
                                     shadow->ownerManager.load(std::memory_order_relaxed) != ManagerOf(*HolderOf(actor)).get());
    if (!on || stale) {
        if (shadow) Remove(id);
        shadow = nullptr;
    }
    if (!on) {
        failedFor.erase(id);
        return;
    }
    if (!shadow) {
        const auto manager = ManagerOf(*HolderOf(actor));
        const Failed attempt{ left.object, actor.Get3D(false), manager.get(), manager ? manager->graph.size() : 0 };
        if (const auto found = failedFor.find(id); found != failedFor.end() && found->second == attempt) return;
        shadow = Build(actor, left);
        if (!shadow) {
            failedFor[id] = attempt;
            spdlog::warn("shadow: none for {:08X} in {:08X}'s left hand; that arm mirrors the right one", left.object->GetFormID(), id);
            return;
        }
        failedFor.erase(id);
        std::unique_lock guard(tableLock);
        table.push_back(shadow);
        tableSize.store(table.size(), std::memory_order_relaxed);
    }
    if (!shadow->loaded.load(std::memory_order_acquire)) {
        if (!loaded(&shadow->holder.manager, &shadow->handles, &kPriority)) return;
        std::scoped_lock guard(shadow->stepLock);
        Ready(*shadow);
    }
    BindWeapon(actor, *shadow);
    shadow->rightMelee.store(rightMelee, std::memory_order_relaxed);
    if (shadow->pairsFire.exchange(pairsFire, std::memory_order_relaxed) != pairsFire) shadow->twinsAt = {};
    LookAtTwins(actor, *shadow);
}

void Drop(std::uint32_t actor)
{
    Remove(actor);
    failedFor.erase(actor);
    ForgetRightTwins(actor);
}

std::uint32_t Pairs(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow ? shadow->pairs.load(std::memory_order_relaxed) : 0;
}

void ReloadTogether(std::uint32_t actor, bool together)
{
    if (const auto shadow = OfActor(actor)) shadow->reloadTogether.store(together, std::memory_order_relaxed);
}

std::uint32_t LeftActions(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow ? shadow->leftActions : 0;
}

std::uint32_t Joined(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow ? shadow->joined.exchange(0, std::memory_order_relaxed) : 0;
}

bool Swings(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->swings && shadow->loaded.load(std::memory_order_acquire);
}

bool Swinging(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->swinging.load(std::memory_order_relaxed);
}

bool Attacking(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->attacking.load(std::memory_order_relaxed);
}

bool TakeBlockOver(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->sink.blockOver.exchange(false, std::memory_order_relaxed);
}

Strikes TakeStrikes(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    if (!shadow) return {};
    return { shadow->sink.swings.exchange(0, std::memory_order_relaxed), shadow->sink.hits.exchange(0, std::memory_order_relaxed) };
}

void Reset()
{
    std::vector<std::uint32_t> actors;
    {
        std::shared_lock guard(tableLock);
        for (const auto& shadow : table) actors.push_back(shadow->actor);
    }
    for (const auto actor : actors) Remove(actor);
    failedFor.clear();
    {
        std::scoped_lock guard(activationLock);
        activations.clear();
    }
    while (!rightTwins.empty()) ForgetRightTwins(rightTwins.begin()->first);
}

bool Activating(const RE::Actor& actor)
{
    const auto manager = ManagerOf(*HolderOf(actor));
    if (!manager) return false;
    std::scoped_lock guard(activationLock);
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(activations, [&](const auto& entry) { return now - entry.second > kActivationLimit; });
    return std::ranges::any_of(activations, [&](const auto& entry) { return entry.first == manager.get(); });
}

void Fire(const RE::Actor& actor, std::string_view start)
{
    if (const auto shadow = OfActor(actor.GetFormID())) {
        shadow->fireLoops.store(!SameName(start, "attackStart"), std::memory_order_relaxed);
        shadow->sink.nextSwing.store(false, std::memory_order_relaxed);
    }
    SendAll(actor, { &start, 1 });
}

void StopFire(const RE::Actor& actor, std::string_view release)
{
    // A single shot's clip plays on past the trigger's release.
    if (const auto shadow = OfActor(actor.GetFormID()); shadow && shadow->fireLoops.load(std::memory_order_relaxed))
        shadow->sink.actionOver.store(true, std::memory_order_relaxed);
    SendAll(actor, { &release, 1 });
}

void Reload(const RE::Actor& actor, float penalty)
{
    if (const auto shadow = OfActor(actor.GetFormID())) {
        shadow->reloadJoined.store(false, std::memory_order_relaxed);
        shadow->reloadPenalty.store(penalty > 0 ? penalty : 1.0F, std::memory_order_relaxed);
        shadow->sink.reloaded.store(false, std::memory_order_relaxed);
    }
    SendAll(actor, kReloadEvents);
}

void Meter(std::uint32_t actor, std::uint32_t rounds, float power)
{
    const auto shadow = OfActor(actor);
    if (!shadow) return;
    shadow->rounds.store(rounds, std::memory_order_relaxed);
    shadow->power.store(power, std::memory_order_relaxed);
}

bool Loaded(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->loaded.load(std::memory_order_acquire);
}

bool Reloaded(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow && shadow->sink.reloaded.exchange(false, std::memory_order_relaxed);
}

std::uint32_t Shots(std::uint32_t actor)
{
    const auto shadow = OfActor(actor);
    return shadow ? shadow->sink.shots.exchange(0, std::memory_order_relaxed) : 0;
}

bool Read(std::uint32_t actor, bool firstPerson, Arm& arm)
{
    const auto shadow = OfActor(actor);
    if (!shadow || static_cast<std::uint32_t>(firstPerson) >= shadow->viewCount) return false;
    const auto& view = shadow->views[firstPerson];
    std::scoped_lock guard(shadow->publishLock);
    // The first steps run the graph into its states from the defaults.
    if (view.updates < 4 || !view.names || view.places.size() != view.names->size()) return false;
    arm.generation = view.generation;
    arm.names = view.names;
    arm.places = view.places;
    arm.shown = view.shown;
    arm.rightTwin = view.rightTwin;
    arm.melee = shadow->melee;
    arm.swings = shadow->swings;
    return true;
}

void LogEvents(bool on)
{
    logEvents.store(on, std::memory_order_relaxed);
}

void Replay(std::size_t index, bool weapon)
{
    std::string event;
    {
        std::scoped_lock guard(seenLock);
        if (index >= seenEvents.size()) return;
        event = seenEvents[index];
    }
    const auto* player = RE::PlayerCharacter::GetSingleton();
    const auto shadow = player ? OfActor(player->GetFormID()) : nullptr;
    if (!shadow || !shadow->loaded.load(std::memory_order_acquire)) return;
    const std::string_view events[]{ event };
    spdlog::info("graph: '{}' to the player's shadow{}", event, weapon ? "'s left weapon graphs" : "");
    if (!weapon) return SendAll(*player, events);
    std::scoped_lock guard(shadow->stepLock);
    if (shadow->released) return;
    for (const auto& view : std::span(shadow->views, shadow->viewCount)) {
        if (view.weapon && view.weapon->manager) SendTo(view.weapon->manager.get(), events);
        if (view.adopted) SendTo(view.adopted.get(), events);
    }
}

void Enable(bool on)
{
    enabled.store(on, std::memory_order_relaxed);
}

void Trace(float seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(seconds));
    traceEnd.store(end.time_since_epoch().count(), std::memory_order_relaxed);
}

std::string Describe(const RE::Actor& actor)
{
    const auto shadow = OfActor(actor.GetFormID());
    if (!shadow) {
        const auto failed = failedFor.find(actor.GetFormID());
        return failed == failedFor.end() ? "shadow: none" : std::format("shadow: none (failed for {:08X})", failed->second.weapon->GetFormID());
    }
    std::scoped_lock guard(shadow->stepLock);
    if (shadow->released) return "shadow: released";
    std::string out = std::format("shadow: {:08X} loaded {} active graph {}", shadow->weapon->GetFormID(), shadow->loaded.load(), shadow->holder.manager->activeGraph);
    for (std::uint32_t index = 0; index < shadow->viewCount; ++index) {
        const auto& view = shadow->views[index];
        const void* graph = Graph(*shadow->holder.manager, index);
        out += std::format(" | {} person: updates {} graph [{}] output {} bones (update {} generate {} physics {}) left weapon graph {}", kViews[index],
            view.updates, DescribeGraph(graph, nullptr), At<std::uint16_t>(graph, kNumBones), At<bool>(graph, kNumBones + 5), At<bool>(graph, kNumBones + 6),
            At<const void*>(graph, kPhysicsWorld) != nullptr, view.adopted ? "adopted" : view.weapon && view.weapon->manager ? "own" : "none");
        // Where the left gun's parts stand: they move when its graph plays.
        const auto& biped = actor.GetBiped(index == 1);
        const auto* clone = biped ? biped->object[kLeftSlot].partClone.get() : nullptr;
        std::string parts;
        const auto collect = [&](auto&& self, const RE::NiAVObject& node) -> void {
            const std::string_view name = node.name.c_str() ? node.name.c_str() : "";
            if (name.starts_with("Weapon") && parts.size() < 400)
                parts += std::format(" {}({:.2f} {:.2f} {:.2f})", name, node.local.translate.x, node.local.translate.y, node.local.translate.z);
            if (const auto* inner = const_cast<RE::NiAVObject&>(node).IsNode())
                for (const auto& child : inner->children)
                    if (child) self(self, *child);
        };
        if (clone) collect(collect, *clone);
        out += std::format(" parts:{} ({} on the shadow)", parts.empty() ? " none" : parts, view.parts.size());
        std::scoped_lock publish(shadow->publishLock);
        for (const std::string_view bone : { "RArm_Hand", "Weapon" }) {
            const auto at = view.names ? static_cast<std::size_t>(std::ranges::find(*view.names, bone) - view.names->begin()) : view.places.size();
            if (at < view.places.size())
                out += std::format(" {}({:.1f} {:.1f} {:.1f})", bone, view.places[at].translate[0], view.places[at].translate[1], view.places[at].translate[2]);
        }
    }
    return out;
}
}
