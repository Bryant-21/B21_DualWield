# Dual Wield

A weapon in each hand in Fallout 4: two pistols, a pistol and a machete, a rifle and a revolver, even two missile
launchers. Each hand has its own trigger, its own magazine and its own reload, in first and third person.

Dual Wield is an F4SE plugin (`B21_DualWield.dll`). It has no `.esp`, so it takes no load order slot.

## Requirements

- Fallout 4 Old Gen 1.10.163, Next Gen 1.10.984 or the latest Anniversary Edition (1.11.x), with F4SE and Address Library.
- [Fusion Framework](https://github.com/Bryant-21/fusion-framework-fo4) 4.1.0. Dual Wield also runs on 2.0.0 or later, and on
  1.8.0 with Fusion HUD to pick an offhand weapon.

Optional: [Fusion HUD](https://github.com/Bryant-21/fusion-hud-fo4). It adds the pick to the favorites wheel and marks the
left-hand weapon in the Pip-Boy list. Without it everything works on the game's own Pip-Boy and HUD, or another mod's that
keeps their layout. HUDFramework is not needed.

No DLC is needed.

## Using it

1. Hold a weapon in your right hand.
2. In the Pip-Boy, select the weapon for your left hand and press **G**, or **LB** on a controller (**Set Offhand**). It
   goes into your left hand at once. Where another mod uses LB, the hint bar shows the button.
3. To empty your left hand, select the same weapon there and press the button again (**Offhand (set)**).
4. For a key that puts the left weapon away and draws it again during play, turn it on under MOD SETTINGS, Dual Wield and
   restart. It is G at first, with no controller button; change both on the Keybindings page.

| | Mouse | Mouse, buttons swapped | Controller |
|---|---|---|---|
| Left weapon | Left button | Right button | Left trigger |
| Right weapon | Right button | Left button | Right trigger |

The swapped buttons are the game's own order: turn on Swap mouse buttons under MOD SETTINGS, Fusion Setup, Features
(Fusion Framework's page). The same switch decides a hand spell beside a weapon and a spell in each bare hand.

- **Both at once:** press both. Guns fire, melee weapons swing, in any pair.
- **Power attacks:** hold the button of a melee weapon, in either hand, as the game has you do for the right one. The
  left one has the game's own hold time, AP cost, damage, perks and stagger, and is refused when you are short of AP.
- **Blocking:** with a melee weapon or fists in either hand, hold both buttons to block, as the block button does; let
  go of either and you lower it. The block is the game's own: less damage, the Blocker perk, the recoil. Beside a
  right gun the left melee weapon
  blocks. Two guns don't block; holding both buttons fires both. On the Keybindings page you can also give blocking a
  key and a controller button of its own, held to block. Neither is set at first.
- **Stimpaks, Stealth Boys and other items you use with an animation:** the left arm is left to the animation and the
  left weapon is out of sight meanwhile, in both views. It comes back afterwards as it was, rounds and all.
- **V.A.T.S.** With two loaded guns, each attack fires both at the selected target. The AP bar includes both guns'
  costs. The right gun sets the burst length. An automatic left gun matches each shot, and a semi-automatic fires
  once per attack. When the left magazine runs out, later attacks cost only the right gun's AP. The left gun
  reloads after V.A.T.S.
- A left-hand Lightsaber uses its sword swing in first and third person, even with the automatic flag.
- **Favorites wheel (Fusion HUD):** select a weapon and press G (L3 on a controller) to put it in your left hand.
- **Reloading:** the reload key reloads each gun that isn't full. A left gun that runs dry reloads by itself while the
  right one keeps firing. Reloads take 25% longer with a weapon in each hand; you can change that or turn it off.
- **Spread:** both guns widen one cone of fire. Each shot spreads both guns by its own weapon's amount, and the
  crosshair shows it.
- **Switching weapons:** when you change the right-hand weapon, the left one comes back beside it about a second later.
  If the new weapon needs both hands (a heavy gun with Heavy guns turned off), the left one is put away and comes back
  when you switch to a weapon that leaves the left hand free.
- **Ammo:** each gun has its own magazine, and both draw on the same rounds in your inventory. The left gun's rounds show to the
  left of the right gun's.
- Two Gatling lasers need at least two fusion cores to load both hands. The counters show shots remaining in each hand.
- **NPCs** that draw a pistol and carry a second one use both. One in four pistol-carrying NPCs gets a second one; you can
  change that or turn it off.
- **Companions:** trade them two pistols and have them equip one. They take the other in the left hand when they draw.
  Take one back to stop it. Super mutants, Strong included, can't: they have no pistol animations.

## What you can't do

- Aim down sights, or throw grenades, while your left hand holds a weapon. Empty it first. A tap of the melee key still
  bashes.
- Use a left melee weapon in V.A.T.S.
- See a left fist weapon's or ripper's own attack. They use a simple generated swing.

## Settings

In game: pause menu, MOD SETTINGS, B21, Dual Wield. The file is `Data/F4SE/Plugins/B21_DualWield.toml`. Changes apply the
next time Fallout 4 starts.

* Set Offhand key and button (Fusion Framework's, on the Keybindings page of the Fusion settings; G and LB at first) - Put the weapon selected in the Pip-Boy into the left hand, or take it out. They change at once.
* Key outside the Pip-Boy (`[DualWield] bToggleKey = false`) - Puts the left weapon away and draws it again during play. G at first, no controller button; both are set on the Keybindings page while this is true.
* Messages (`[DualWield] bNotifications = true`) - The messages in the corner of the screen about the left hand: the offhand you set or cleared, what went into the hand, or why nothing did. `false` turns them off.
* NPCs (`[DualWield] bNPCs = true`) - NPCs fire a second pistol with the left hand.
* Second pistols (`[DualWield] iSecondPistolChance = 25`) - Percent of NPCs with a pistol that get a second one like it when they draw, 0 to 100. Needs `bNPCs`. Never companions, named NPCs, settlers or super mutants, and never a legendary gun. You can loot the second pistol.
* Companions (`[DualWield] bCompanions = true`) - Companions hold and fire a second pistol you give them, whatever `bNPCs` says.
* Heavy guns (`[DualWield] bHeavyWeapons = true`) - Allow missile launchers, Fat Mans, miniguns and the like. Off: a heavy gun always takes both hands.
* Reload penalty (`[DualWield] iReloadPenalty = 25`) - How much longer reloads take with a weapon in each hand, in percent: 0, 25, 50, 75 or 100.
* Shot spacing (`[DualWield] fSemiAutoSeconds = 0.2`) - Least seconds between two shots of a semi-automatic left gun.
* Raise time (`[DualWield] fRaiseSeconds = 0.15`) - Third person: seconds lowered guns get to come up before the left one fires.
* Input log (`[DualWield] bLogInput = false`) - Writes every attack click to `B21_DualWield.log`. Turn it on before you report a hand that doesn't fire.

The pose of your arms is under `[Pose]`. Distances are in game units.

* Reload (`fLowerSeconds = 0.25`, `fLowerDistance = 45.0`, `fLowerDegrees = 20.0`, `fLowerOutDegrees = 15.0`) - Seconds the guns take to go down and come back up, how far they drop in first person, and how far forward and out to the side the arms hang in third person.
* Spacing (`fSpread = 3.0`, `fGap = 8.0`) - How much further out each gun sits in first person, and the least distance from the centre to each gun.
* Left fist and ripper swing (`fSwingSeconds = 0.5`, `fSwingDegrees = 45.0`, `fSwingReach = 10.0`) - Its duration, its arc and how far the arm reaches.
* Left spell cast (`fCastSeconds = 0.1`) - For mods that add hand spells: seconds the arm takes from one part of the cast to the next.

## Compatibility

- **Modded weapons** work. They need no patch.
- **Animation mods:** the left gun plays the same animations your right hand would, mirrored.
- **Tacticool:** both guns stay in your hands and lower together at rest. A left shot or reload raises the left gun, and it goes back down a few seconds later.
- Can be installed mid-game.

## Uninstalling

Empty your left hand, save, quit, and remove the mod.

## Languages

English, French, German, Italian, Spanish, Latin American Spanish, Polish, Brazilian Portuguese, Russian, Japanese,
Korean, Traditional Chinese and Simplified Chinese. They follow Fusion Framework's language.

## For animators

Put `<clip>_l.hkx` or `<clip>_r.hkx` beside a weapon's animation, and that hand plays it while dual wielding. No plugin
or behavior file is needed.

- [Animation guide](docs/authoring-hand-animations.md): what to animate in each clip, step by step.
- Sample: a first-person 10mm reload that spins both pistols. The optional download
  `B21_DualWield-Sample-Spin-Reload.zip` has the clips, their 3ds Max scenes and the scripts.

## Building from source

Needs Visual Studio with C++23 and [xmake](https://xmake.io). Clone with submodules, then:

```
xmake f -p windows -a x64 -m releasedbg -y
xmake build B21_DualWield
```

The DLL, its config and the translation tables are staged in `F4SE/Plugins`.

How AI tools were used: [AI_CONTRIBUTIONS.md](AI_CONTRIBUTIONS.md).

## License

Copyright (C) 2026 Bryant21

Dual Wield is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License
as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version
(`GPL-3.0-or-later`). See [LICENSE](LICENSE).
