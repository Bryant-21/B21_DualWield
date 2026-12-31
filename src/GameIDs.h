#pragma once

namespace dw::ids {
// VATSMenuPrivate::VatsMenuObj::QueueAction and its queued attack count, before adding the new attack.
// OG 0xBD8890, AE 0xB19D30. A burst split by a reload is still one entry.
inline constexpr REL::VariantID QueueVatsAction{ 32662, 2224747 };
inline constexpr std::ptrdiff_t kQueuedVatsActions = 0x1228;
// ActionPoints::GetWeaponAttackActionPoints (OG 0x6992C0, AE 0x6F7900) and VATSMenuPrivate::GetNumVATSRoundsToFire.
inline constexpr REL::VariantID WeaponAttackAP{ 85995, 2209661 };
inline constexpr REL::VariantID VatsRounds{ 1076921, 2224734 };
// VATS::ProcessEvent(WeaponFiredEvent, ...), which spends a shot from the command (OG 0xFE5290, AE 0xE5D350).
inline constexpr REL::VariantID VatsWeaponFired{ 651348, 2237214 };
// BGSDefaultObjectManager::GetDefaultObject (OG 0x6ACD0, AE 0x308100). UseAmmo requests index 109 on both.
inline constexpr REL::VariantID GetDefaultObject{ 819830, 2192850 };
// EquippedWeaponData::StopLoopingFireSounds(): stops that hand's looping attack sound (an automatic gun's), which
// Fire's PlayFireSounds starts (OG 1.10.163 0xE6F5D0, AE 1.11.240 0xD30A80).
inline constexpr REL::VariantID StopLoopingFireSounds{ 815659, 2232277 };
// Actor::SetAttackState(BGSEquipIndex, ATTACK_STATE_ENUM): that hand's (OG 1.10.163 0xE00870, AE 1.11.240 0xCD1D50).
inline constexpr REL::VariantID SetAttackState{ 873525, 2231116 };
// What ActorStateManager::SetStatesAfterAction does for a melee attack action: AIProcess::FindAttackData(Actor*, const
// BSFixedString& event, NiPointer<BGSAttackData>&) puts the race's attack data for that event in the actor's process
// (AE 1.11.240 0xD0D490), where the hit and swing handlers read it; Actor::StartMeleeAttack(BGSEquipIndex, const
// NiPointer<BGSAttackData>&) starts that hand's attack (AE 0xCD2870).
inline constexpr REL::VariantID FindAttackData{ 1024106, 2232006 };
inline constexpr REL::VariantID StartMeleeAttack{ 1361071, 2231139 };
// SendHUDMessage::SendFlashMeterMessage(const ActorValueInfo*): the HUD meter of that actor value flashes, as for a power
// attack refused while the last one cools down (AE 1.11.240 0xA376C0).
inline constexpr REL::VariantID FlashMeter{ 244187, 2222449 };
// AimModel::ApplyAimAdjust(NiPoint2&): how far its recoil moved since the last call, yaw and pitch in radians (OG
// 1.10.163 0x842F90, AE 1.11.240 0x837040).
inline constexpr REL::VariantID ApplyAimAdjust{ 912013, 2214975 };
// AttackBlockHandler::HandleLeftAttackEvent(const ButtonEvent*): the aim / block button. Only called here (AttackEvent
// routes a press to it); the detour is FusionFramework's (lefthand::AddAttackHandler).
inline constexpr REL::VariantID HandleLeftAttack{ 437499, 2234892 };
// AttackBlockHandler::HandleRightAttackEvent(const ButtonEvent*): the attack button (OG 0xF4B080, AE 1.11.240 0xDE13C0).
inline constexpr REL::VariantID HandleRightAttack{ 300076, 2234896 };
// MiddleHighUtil::AddActorWeaponsToTargetKeywords(const Actor&, BSScrapArray<const IKeywordFormBase*>&): the keyword
// sets of the weapons in both hands, which the engine matches the race's weapon animation sets against
// (OG 0xE85020, AE 1.11.240 0xD47EF0).
inline constexpr REL::VariantID WeaponKeywords{ 9003, 2232588 };
// MagicCaster (ActorMagicCaster's base; Actor::magicCasters[0] is the left hand's): its state, an int; the same on
// AE 1.11.240 (LeftHandSpellCastHandler's handler tests caster+0x30 == 1). CommonLibF4
// has no layout for the class.
inline constexpr std::ptrdiff_t kCasterState = 0x30;
// BSPCMouseDevice on 1.11.240: the buttons its raw input last gave it, one bit each (Poll turns the change against the
// byte before it into button events). A test aid's only; 1.10.163 reads DirectInput instead.
inline constexpr std::ptrdiff_t kMouseButtonsAE = 0x71;
// BSPCKeyboardDevice on 1.11.240: one byte per virtual-key code, what its raw input last gave it
// (ProcessWinPCRawInput); Poll turns the change against the copy at 0x70 into button events. A test aid's only.
inline constexpr std::ptrdiff_t kKeyboardKeysAE = 0x170;
// The left weapon's own animation (Shadow.cpp): a second character graph and the left weapon's graph. Every
// AE id checked against its 1.11.240 body.
// IAnimationGraphManagerHolder::CreateAnimationGraphManager(const char* project): builds a manager with one graph
// through the holder's own ConstructAnimationGraph, synchronously. The (const BSScrapArray<BSStaticStringT<260>>&)
// overload: one graph per project, as an actor's manager has (third person, then the player's first person).
inline constexpr REL::VariantID CreateAnimationGraphManager{ 532453, 2214553 };
inline constexpr REL::VariantID CreateAnimationGraphManagers{ 1302676, 2214554 };
// IAnimationGraphManagerHolder::SetAnimationGraphTargets(NiAVObject&, bool mapBones): binds the graphs to the bones of
// that 3D by name (BShkbUtils::CreateBoneMapping keeps node pointers, so a later rename does not undo it). The
// (const BSScrapArray<NiAVObject*>&, bool) overload binds graph i to node i; BSAnimationGraphManager::SetTargets
// refuses a graph already bound to another node.
inline constexpr REL::VariantID SetAnimationGraphTargets{ 1340816, 2214556 };
inline constexpr REL::VariantID SetAnimationGraphTargetsEach{ 1500433, 2214557 };
// BSAnimationGraphManager::SetActiveGraph(uint32_t): the graph that is updated and gets events (PlayerCharacter::
// PostCreateAnimationGraphManager makes it 1, first person; AE 1.11.240 0x130F1E0).
inline constexpr REL::VariantID SetActiveGraph{ 121579, 2256665 };
// IAnimationGraphManagerHolder::UpdateAnimationGraphManager(const BSAnimationUpdateData&).
inline constexpr REL::VariantID UpdateAnimationGraphManager{ 1492656, 2214536 };
// BSAnimationGraphManager::ProcessGraphEvent(const BSFixedString&): an event to the active graph, then to every
// dependent manager (a weapon's graph is one of its actor's).
inline constexpr REL::VariantID ProcessGraphEvent{ 1199489, 2256664 };
// BSAnimationGraphManager::ProcessEvent(const BSAnimationGraphEvent&, BSTEventSource<BSAnimationGraphEvent>*): an event
// from the manager's active graph (a clip's annotation), which it passes on to its dependent managers (OG 1.10.163
// 0x1609270, AE 1.11.240 0x130FCC0).
inline constexpr REL::VariantID GraphOutput{ 263805, 2256674 };
// BSAnimationGraphManager::AddDependentManager(const BSTSmartPointer<BSAnimationGraphManager>&, bool linkChannels) and
// RemoveDependentManager(const BSTSmartPointer<BSAnimationGraphManager>&).
inline constexpr REL::VariantID AddDependentManager{ 1503899, 2256666 };
inline constexpr REL::VariantID RemoveDependentManager{ 771484, 2256669 };
// BSFlattenedBoneTree::ConvertNodeTree(NiNode*): a plain node skeleton as a bone tree (a new root; anything else comes
// back as it was). PlayerCharacter::Load3D makes the actor's own skeleton with it. 1.11.240 0x16C5C30.
inline constexpr REL::VariantID ConvertNodeTree{ 633230, 2270063 };
// BSModelDB::DBTraits::Create(BSTSmartPointer<BSResource::Stream>&, const char* name, const ArgsType&, NiPointer<NiNode>& root,
// uint32_t& type): the loader BSModelDB::Demand runs for a path's first demand, callable outside the cache. 1.11.240 0x17B39B0.
inline constexpr REL::VariantID CreateModel{ 817372, 2275145 };
// BSDirectAtModifierInterface's vtable (OG 1.10.163 0x2D51998, AE 1.11.240 0x25798D8; CommonLibF4 has the AE id only):
// slot 1 GetTargetInfoImpl(const hkbContext&, CONTEXT, hkBool&, hkVector4f&, hkQsTransformf&), where the third-person
// graph's BSDirectAtModifier gets its aim target (OG 0xF9AC50, AE 0xE18CA0; no OG function id).
inline constexpr REL::VariantID DirectAtInterfaceVtable{ 1202797, 1202797, 4826551 };
// BGSAnimationSystemUtils::RequestAnimationSubGraph(const Actor&, const BSAnimationGraphManager&, const Role&,
// const BSScrapArray<const IKeywordFormBase*>&, const IO_TASK_PRIORITY&, BSTSmallArray<SubgraphHandle, 2>&,
// BSTSmallArray<SubgraphIdentifier, 2>&): the race's subgraph for those keywords, into each graph of that manager (the
// first one as third person, the others as first person), and the subgraph's idle roots into the actor's process.
inline constexpr REL::VariantID RequestAnimationSubGraph{ 185117, 2236382 };
// AnimationSystemUtils::ReleaseSubGraph(const BSTSmartPointer<BSAnimationGraphManager>&, BSTSmallArray<SubgraphHandle,
// 2>&): releases from that manager. BGSAnimationSystemUtils::ReleaseSubGraph(const Actor&, ...) releases from the
// actor's own manager instead, where a handle of the same subgraph is the actor's.
inline constexpr REL::VariantID ReleaseSubGraph{ 7503, 2214336 };
// AIProcess::RemoveSubGraphIdleManagerRoot(const SubgraphIdentifier&): takes back one count of the idle root the
// request added (AE 1.11.240 0xD32DA0, inlined into the release functor there).
inline constexpr REL::VariantID RemoveSubGraphIdleRoot{ 1201044, 2232323 };
// AnimationSystemUtils::IsAnimationSubGraphLoaded(const BSTSmartPointer<BSAnimationGraphManager>&,
// const BSTSmallArray<SubgraphHandle, 2>&, const IO_TASK_PRIORITY&).
inline constexpr REL::VariantID IsAnimationSubGraphLoaded{ 367210, 2214335 };
// MagicCaster::State. A held concentration spell sits at 6 (in game: Flames, 1 on the press, 6 until the
// release); Northern Fables sees a concentration staff at 5.
enum CasterState : std::int32_t { kCasterIdle, kCasterRequest, kCasterCharge, kCasterReady, kCasterCast, kCasterFindTargets, kCasterConcentrate };
}
