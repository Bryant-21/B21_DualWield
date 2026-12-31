# Left- and right-hand animations for dual wielding

**Do I animate only the left hand for a left animation?** Yes: the left arm, and the gun in it.

| Clip | You animate | Ignored, leave it in the ready pose |
|---|---|---|
| `wpnreload_l.hkx` | the left arm (`LArm_Collarbone` down to the fingers), `Weapon` and its parts (`WeaponMagazine`, `WeaponBolt`...) | the right arm |
| `wpnreload_r.hkx` | the right arm, `Weapon` and its parts | the left arm |

Both clips use the one `Weapon` bone in the skeleton. In an `_l` clip it is the **left** gun, in an `_r` clip the right one.
One clip is enough: a lone `wpnreload_l.hkx` works with no other file. No plugin, behavior or subgraph changes are needed.

## Files

Put the clip beside the one it replaces, with `_l` or `_r` before the extension, loose or in a BA2:

```
Meshes/Actors/Character/_1stPerson/Animations/pistol/wpnreload.hkx     the game's clip, untouched
Meshes/Actors/Character/_1stPerson/Animations/pistol/wpnreload_l.hkx   the left hand's
Meshes/Actors/Character/_1stPerson/Animations/pistol/wpnreload_r.hkx   the right hand's while dual wielding
```

- Use the folder the game takes the original from. A weapon can list several folders; the first that has the clip wins, so
  a weapon's own folder comes before a shared one.
- First and third person are separate clips in separate folders (`Character/_1stPerson/Animations` and
  `Character/Animations`). With only the first-person one, third person keeps the game's animation.
- The name says what it is: `reload` is a reload; `melee`, `bash` or `attack` an attack; `fire` a shot.
- `_l` plays for any left weapon that uses the folder. `_r` plays only while the left hand holds a weapon.

## The sample

`B21_DualWield-Sample-Spin-Reload.zip` is a first-person reload for the 10mm and the other guns in the `pistol` folder: the
left gun spins end over end, the right one spins flat, both magazines drop and both guns go down to the belt for new ones.
Install it like a mod, hold a 10mm in each hand, fire a few rounds and reload. `Source/Spin Reload` holds the two 3ds Max
scenes (CAT rig, no gun or hand meshes), the scripts
that built them and a README.

## Make a left reload, step by step

1. **Rig.** Open the sample's `wpnreload_l.max` and key over it, or load the first-person skeleton in your own tool and
   import the weapon's `wpnidleready.hkx`.
2. **Ready pose.** The clip must start and end in the pose the left hand rests in: the right hand's ready pose mirrored
   across the middle of the view, 3 units further out (`fSpread`). Frame 0 of the sample is that pose for the 10mm.
3. **The gun.** In the skeleton `Weapon` is a child of `RArm_Hand`. Constrain it to `LArm_Hand` while you animate, then bake
   it, so it has its own keys. The sample lets go of the hand for the spin and turns about the trigger guard.
4. **Animate** the left arm, the fingers, `Weapon`, `WeaponMagazine` and `WeaponBolt`. Leave `LArm_Collarbone` where the rig
   has it and only turn it.
5. **Leave room for the blends.** The arm eases into your clip over its first 0.3 s and out of it over 0.2 s from `reloadEnd`.
   The sample spins from 0.33 s and is back in the ready pose at 2.87 s, where its `reloadEnd` is.
6. **Events.** Keep the ones the game's clip has, at your own times:

   | Event | Sample, left | What it does |
   |---|---|---|
   | `SoundPlay.WPNPistol10mmReloadMagOut` / `MagIn` / `BoltClose` | 1.43 / 2.07 / 2.53 s | sounds |
   | `reloadComplete` | 2.10 s | the rounds go into this hand's gun |
   | `initiateStart` | 2.73 s | the game's own, kept |
   | `reloadEnd` | 2.87 s | the game takes the arm back |

   A fire clip needs `WeaponFire` (the shot); a melee clip `weaponSwing` and `HitFrame` (the hit).
7. **Export** a normal, not additive, clip for the first-person skeleton to `pistol/wpnreload_l.hkx`.
8. **Right hand, if you want one:** the same with the right arm, starting and ending in the game's own ready pose, as
   `wpnreload_r.hkx`. The mod does not move the right arm while your clip plays, so place it clear of the left gun.

## Pairs: both `_l` and `_r`

An action with both clips is one two-handed move. Author both on one timeline.

- Reload: only when both guns need one (both empty, or both missing rounds when the reload key is pressed). With one gun empty,
  only that hand plays its clip.
- Starting it from either hand starts both on the same frame. The left clip follows the right clip's time; a shorter left
  clip holds its last frame, so give the right one the full length.
- Each gun loads, fires or hits on its own clip's event.
- The right gun can't fire during a paired reload. Fire: either trigger fires both guns, and only when both are semi-automatic.
  Melee: either button starts both.

With one clip only, that hand plays it alone.

## Idles and movement

A shot, reload or attack needs only its own `_l` clip. At rest it is all or nothing: the left arm shows your `_l` idle or
walk only while **every** idle and movement clip playing has an `_l`. Otherwise it mirrors the right arm, as without any
clips. Additive layers (`...add.hkx`) never count and need no copies.

## It doesn't play

Read `Documents/My Games/Fallout4/F4SE/B21_DualWield.log`:

| Line | Meaning |
|---|---|
| `... "_l" and ... "_r" twins` | How many of your clips were found for the weapons in hand. No such line: none. Check the folder and the name. |
| `'wpnreload' plays its "_l" clip on the left arm` | It works. |
| `pair: ... starts on both hands` | The pair works. |
| `'...' has no "_l" clip: at rest the left arm mirrors the right one` | An idle or movement clip still needs its `_l`. |

`FusionFramework.log` in the same folder lists every clip it found (`ClipSwap: twin ...`). `ClipSwap: ... lacks the ... its
original has` means an `_r` clip is missing that event and is not used.

- **The left arm jumps at the start or end:** the first or last pose is not the mirrored ready pose, or the move starts
  before 0.3 s.
- **The gun floats beside the left hand:** `Weapon` was not baked, and still follows the right hand.
- **The left gun never loads:** `reloadComplete` is missing.

## Limits

- Clips replace clips. They can't add an action the weapon doesn't have.
- `SoundPlay` events in an `_l` clip are not heard. In a pair, the `_r` clip's are.
- Automatic, charging (minigun) and hold-to-power (Gauss) fire never pairs.
- NPCs play the clips, but their hands never pair.
