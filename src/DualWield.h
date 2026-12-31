#pragma once

namespace fusionframework::config {
class Store;
}
namespace RE::BSScript {
class IVirtualMachine;
}

namespace dw {
// B21_DualWield.toml, shared by the reader and the Fusion settings page.
fusionframework::config::Store& SettingsStore();
// The Fusion settings page (MOD SETTINGS > Fusion > Dual Wield); call at data ready.
void RegisterSettingsPage();
// Game data ready.
void Load();
// Before a save and a load: the player's reload-speed modifier comes off, so no save keeps it.
void ClearReloadPenalty();
// Before a load: the last game's per-actor timers, kept offhand and input do not carry into the next.
void BeforeLoad();
bool RegisterPapyrus(RE::BSScript::IVirtualMachine* vm);
}
