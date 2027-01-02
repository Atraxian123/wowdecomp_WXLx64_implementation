# Spell FX hooks

The client reports the moments of a spell's life as events, numbered as retail's `SpellVisualEvent.StartEvent / EndEvent`
(1 to 12; 14 to 17 have this client's own meaning). The hooks only report.
The hooks themselves only report. The dispatcher below listens to them and draws your own visuals.

## Files

| File | What it is |
|---|---|
| `SpellFxHub.h` | Events, context, start/end pairing, listeners. No engine headers. |
| `SpellFxHooks.h/.cpp` | The functions the client calls, `Subscribe`, and the log listener. |
| `SpellFxArea.h` | Which spells count as area (14) or zone (16) spells. |
| `SpellFxData.h` | The sidecar tables and CSV reader. |
| `SpellFxDispatcher.h` | Picks the visual, matches events to kits, tracks what to stop. |
| `SpellFxRuntime.h/.cpp` | The client side: models, sounds, stock suppression, missiles. |
| `Tools/WxlModuleTest/run_spellfx_tests.sh` | Tests the hub and dispatcher off the client. |

## The dispatcher

The dispatcher reads the CSVs, picks a visual for the spell, and plays its rows when the events arrive.

### Effects added

| Type | Effect | `Ref` is | Other columns used | Ends on its own | Confirmed in game |
|---|---|---|---|---|---|
| 1 | Procedure | `ProcedureID` in `SpellVisualProcedures.csv` | | some (see below) | not yet |
| 2 | Model | `EffectNameID` in `EffectNames.csv` | `Attachment`, `Scale` | with `EndEvent` 0, 13, 15 | not reported per effect |
| 3 | Camera shake | `SpellEffectCameraShakes.dbc` ID | | yes | not yet |
| 5 | Sound | `SoundEntries.dbc` ID | | with `EndEvent` 0, 13, 15 | not reported per effect |
| 6 | Animation | `AnimationData.dbc` ID | | with `EndEvent` 0, 13, 15 | not yet |
| 7 | Shadowy | `ID` in `ShadowyEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 11 | Dissolve | `ID` in `DissolveEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 12 | Edge glow | `ID` in `EdgeGlowEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 13 | Beam | `SpellChainEffects.dbc` ID | | with `EndEvent` 0, 13, 15 | not yet |
| 10 | Unit sound | sound kind 0 to 13 | | yes | not yet |
| 19 | Screen effect | `ScreenEffect.dbc` ID | | no, needs an end event | not yet |
| 20 | Ground decal | `ID` in `DecalEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 8 | Emission | `ID` in `EmissionEffects.csv` | | play-once: after `DurationMs` | not yet |
| 9 | Outline | `ID` in `OutlineEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 17 | Barrage | `ID` in `BarrageEffects.csv` | | play-once: after `Count` shots | not yet |
| 16 | Gradient | `ID` in `GradientEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |
| 101 | Model fade (ours) | `ID` in `ModelFadeEffects.csv` | | with `EndEvent` 0, 13, 15 | not yet |

Also added: replacement missiles (`Missiles.csv`) and suppression of the stock visual.

Not added: retail types 4, 14 and 18, target type 5.

### Building the client

From a Developer PowerShell, in the repository root:

```powershell
cmake -S . -B build/x64 -G "Visual Studio 17 2022" -A x64
cmake --build build/x64 --config Release --target WowClient --parallel
```

The client is written to `bin/Win/WowClient64.exe`. New `.cpp` files in `SpellFx` are picked up by CMake on their own.
The CSVs are not compiled: they are read at run time, so editing one only needs a client restart.

The logic (not the client code) can be tested with `sh Tools/WxlModuleTest/run_spellfx_tests.sh` (needs `g++`).

### Installing

1. Copy the `SpellFx` folder next to the client's exe (`bin/Win/SpellFx/`).
2. Add to `WXLSetup.ini`:

```ini
[SpellFx]
Enabled=1         ; 0 = no dispatcher
SuppressStock=1   ; 0 = stock visuals and missiles stay, yours play on top
Folder=SpellFx
Log=1             ; needs [Log] Enabled=1
```

### Filling in the CSVs

Cells are separated by `;`. A line starting with `#` is ignored. Columns are found by name, and a missing one takes its default.

```
Spells.csv (SpellID -> VisualID)
  Events.csv (VisualID: when, on whom -> KitID)
    KitEffects.csv (KitID: what -> Ref)
  Visuals.csv (VisualID -> MissileSetID)
    Missiles.csv (MissileSetID: one row per missile)
```

| File | Columns |
|---|---|
| `Spells.csv` | `SpellID;VisualID;Priority;Weight;ConditionID1;ConditionID2;ConditionID3;PickMode` |
| `Visuals.csv` | `VisualID;MissileSetID` |
| `Events.csv` | `VisualID;StartEvent;EndEvent;Target;KitID;MissileSlot;StartOffsetMs;EndOffsetMs` |
| `KitEffects.csv` | `KitID;EffectType;Ref;Attachment;Scale` |
| `EffectNames.csv` | `EffectNameID;ModelPath;Scale` |
| `Missiles.csv` | `MissileSetID;Slot;EffectNameID;MotionID;SoundID;ImpactAttachment;LaunchAttachment;FollowHeight;FollowDropSpeed;FollowApproach;FollowFlags` |
| `SpellVisualProcedures.csv` | `ProcedureID;CharProc;CharParamZero;CharParamOne;CharParamTwo;CharParamThree` |
| `Conditions.csv` | `ConditionID;Type;Target;Value1;Value2;Compare;Negate;ElseGroup` |

### The files, one by one

An ID is a number you choose, except where it points into a `.dbc`. A row that lacks a required value is skipped without a message.

#### Spells.csv

Says which spells the dispatcher draws, and with which visual. Several rows may share a `SpellID`.

| Column | Meaning | Empty |
|---|---|---|
| `SpellID` | `Spell.dbc` ID | required |
| `VisualID` | your visual, used by `Visuals.csv` and `Events.csv` | required |
| `Priority` | the highest one wins | 0 |
| `Weight` | share of a `random` pick between equal priorities | 1 |
| `ConditionID1` to `3` | rows of `Conditions.csv`; all must hold | 0 |
| `PickMode` | `random` or `alternate`; read from the first of the tied rows | random |

#### Visuals.csv

Gives a visual its missiles. A visual with no missiles needs no row.

| Column | Meaning |
|---|---|
| `VisualID` | the visual |
| `MissileSetID` | a set in `Missiles.csv` |

#### Events.csv

The timeline of a visual: which kit plays, when and on whom. One row per moment.

| Column | Meaning | Empty |
|---|---|---|
| `VisualID` | the visual | required |
| `StartEvent` | event number that starts the kit | required |
| `EndEvent` | event number that stops it; 0 or 13 = play once | 0 |
| `Target` | 1 to 4, see above; without it nothing plays | 0 |
| `KitID` | a kit in `KitEffects.csv` | required |
| `MissileSlot` | only for this missile (events 4, 5, 6) | every missile |
| `StartOffsetMs` | wait this long after `StartEvent` | 0 |
| `EndOffsetMs` | keep the effect this long after `EndEvent` (not for play-once rows) | 0 |

**Offsets.** They cannot be negative. A delayed play-once row of a lasting moment (precast, travel, aura, area, channel, zone)
is dropped if that moment ends first. A delayed held row is dropped if it would stop before it started.

#### KitEffects.csv

What a kit does. Rows with the same `KitID` play together.

| Column | Meaning | Empty |
|---|---|---|
| `KitID` | the kit | required |
| `EffectType` | 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16, 17, 19, 20 or 101 | required |
| `Ref` | what the type points to, see "Effects added" | required (0 is valid for type 6: Stand) |
| `Attachment` | M2 attachment, type 2 only | 19 |
| `Scale` | multiplies the model's scale, type 2 only | 1.0 |

#### EffectNames.csv

The models, used by type 2 rows and by missiles.

| Column | Meaning | Empty |
|---|---|---|
| `EffectNameID` | your ID | required |
| `ModelPath` | path inside the client data, as in `SpellVisualEffectName.dbc` | required |
| `Scale` | base size | 1.0 |

#### Missiles.csv

One row per missile model. All rows of a set launch together.

| Column | Meaning | Empty |
|---|---|---|
| `MissileSetID` | the set | required |
| `Slot` | number that `MissileSlot` in `Events.csv` refers to | 0 |
| `EffectNameID` | the model | required |
| `MotionID` | `SpellMissileMotion.dbc` ID | 0 (straight) |
| `SoundID` | `SoundEntries.dbc` ID carried by the missile | 0 (silent) |
| `ImpactAttachment` | M2 attachment on the target it flies to | 34 |
| `LaunchAttachment` | M2 attachment on the caster it leaves from | client default |
| `FollowHeight`, `FollowDropSpeed`, `FollowApproach`, `FollowFlags` | ground following, as `SpellVisual.dbc` `MissileFollowGround…` | none |

#### SpellVisualProcedures.csv

One `CharProc` slot of `SpellVisualKit.dbc` per row, used by type 1 rows.

| Column | Meaning | Empty |
|---|---|---|
| `ProcedureID` | your ID | required |
| `CharProc` | procedure number, see "Procedure (1)" | required |
| `CharParamZero` to `CharParamThree` | its parameters | 0 |
| `Comment` | your note; not read | |

#### EdgeGlowEffects.csv, ShadowyEffects.csv, GradientEffects.csv

The looks of effect types 12, 7 and 16. Colours are `0xRRGGBB` or decimal. Times are in seconds.

| Column | In | Meaning | Empty |
|---|---|---|---|
| `ID` | all | your ID | required |
| `ApplicationPoint` | all | which parts of the unit, see below | 0 = everything |
| `Color` | glow, shadowy | the colour | white |
| `ColorBottom`, `ColorTop` | gradient | the two ends of the blend | white |
| `Intensity` | glow | brightness | 1.0 |
| `Opacity` | shadowy, gradient | 0 to 1 | 0.5 |
| `Power` | glow, shadowy | higher = closer to the edges | 2.0 |
| `Bottom`, `Top` | gradient | heights of the two colours, 0 = feet, 1 = head | 0, 1 |
| `FadeIn`, `FadeOut` | all | fade times | 0.3 |
| `Duration` | all | how long a row that plays once stays, between the fades | 1.0 |

**ApplicationPoint** is a bitmask with the ghost module's values. Add the numbers of the parts you want (decimal or `0x`).

| Value | Part |
|---|---|
| 1 | mount |
| 2 | body, with helm, shoulders, belt buckle and collections |
| 4 | main-hand and two-handed weapon |
| 8 | off-hand weapon |
| 16 | ranged weapon |
| 32 | shield |
| 64 | quiver or ammo |
| 2147483648 (`0x80000000`) | any other attached model |

For example 6 is body and main hand, 44 is both hands and the shield.

**Stacking.** Looks on a unit are separate passes, drawn in the order they started, each with its own fade (8 per unit at most).
They are drawn over the solid and alpha-tested parts of the unit, its weapons and its mount. Blended parts are left alone.
They are units-only, and a gradient cannot make parts of a model see-through.

#### ModelFadeEffects.csv

Effect type 101 makes the model itself see-through, as the ghost module does.

| Column | Meaning | Empty |
|---|---|---|
| `ID` | your ID | required |
| `Alpha` | opacity left, 0 to 1 | 0.5 |
| `Ramp` | share of the height, from the feet, over which opacity rises from 0 to `Alpha`; 0 = none | 0 |
| `FadeIn`, `FadeOut`, `Duration` | as for the looks above | 0.3, 0.3, 1.0 |
| `ApplicationPoint` | as for the looks above | everything |

* Without a ramp the client still draws the model, so lighting and texture animation stay.
* With a ramp the module's own draw replaces it: the faded part is **unlit** and its textures do not animate.
* Of several fades on a part, the one leaving the least opacity wins.
* Blended batches stay as they are. Overlapping surfaces show through each other, and something drawn after the unit may
  be hidden behind it. For a plain fade of a whole unit, procedure 14 (the client's own transparency) handles that better.

#### DissolveEffects.csv

Effect type 11. A mask texture eats the model away: where (model texture alpha x mask alpha) is at or under the cutoff,
nothing is drawn. The cutoff moves from `CutoffStart` to `CutoffEnd`.

| Column | Meaning | Empty |
|---|---|---|
| `ID` | your ID | required |
| `Texture` | mask `.blp`, client path; its **alpha channel** is the mask | required |
| `Mapping` | `env` (by the direction the surface faces), `uv1` or `uv2` (the model's UV sets) | `env` |
| `CutoffStart` | 0 = fully visible | 0 |
| `CutoffEnd` | 1 = fully gone | 1 |
| `FadeMs` | time from start to end cutoff | 1000 |
| `HoldMs` | how long a play-once row stays at the end cutoff | 0 |
| `ReturnMs` | time back to `CutoffStart` once over; 0 = the model is whole again at once | 0 |
| `TileU`, `TileV` | how often the mask repeats | 1 |
| `ApplicationPoint` | as for the looks above | everything |

* To disappear: 0 to 1. To appear: 1 to 0.
* To stay gone until an event, give the row that end event. With `EndEvent` 13 it lasts `FadeMs` + `HoldMs`.
* The mask's alpha needs a range of values: a black-and-white alpha makes everything vanish in one step.
* The client's own shaders draw what is left, so lighting and animation stay. The model texture's alpha counts only on
  alpha-tested batches (on solid ones it is not opacity).
* Needs a depth buffer with stencil; without one the log says so and nothing dissolves.
* While a part dissolves, a model fade (101) on it is ignored.

#### DecalEffects.csv

Effect type 20: a texture laid on the ground. With target 1, 2 or 4 it follows the unit; with target 3 it stays at the position.

| Column | Meaning | Empty |
|---|---|---|
| `ID` | your ID | required |
| `Texture` | `.blp`, client path; give it a transparent border | required |
| `Radius` | half its width, in yards | 5 |
| `Color` | tint | white |
| `Opacity` | 0 to 1 | 1.0 |
| `Spin` | degrees per second | 0 |
| `FadeIn`, `FadeOut`, `Duration` | seconds; `Duration` for a play-once row | 0.3, 0.3, 1.0 |

#### Beams, unit sounds and screen effects

These point into the client's own `.dbc` files, so they have no CSV.

* **Beam (13):** one beam from the caster through the row's targets in order (target 2 or 4), or to the position (3).
  Give a channel or aura beam its end event. A play-once beam lasts as the chain record says.
* **Unit sound (10):** the sound of the unit's own creature or race. `Ref`: 0 exertion, 1 exertion critical, 2 injury,
  3 injury critical, 4 stun, 5 stand, 7 wing flap, 8 alert, 9 crushing blow, 10 wing glide, 11 jump start, 12 jump end, 13 fall injury.
* **Screen effect (19):** only when the row's target is you. Needs an end event. The newest one wins.

#### OutlineEffects.csv

Effect type 9. Columns: `ID;Color;Width;Opacity;FadeIn;FadeOut;Duration;ApplicationPoint`. `Width` is in screen pixels (2),
`Opacity` 0 to 1 (1). Outlines stack like the other looks. Two-sided parts get none, hard edges can leave small gaps, and a
part that is dissolving loses its outline.

#### EmissionEffects.csv

Effect type 8: models spawned again and again around a unit or a position.

| Column | Meaning | Empty |
|---|---|---|
| `ID`, `EffectNameID` | your id; the model | required |
| `Radius` | yards | the spell's radius, else 5 |
| `IntervalMs` | time between spawns, at least 50 | 250 |
| `Count` | models per spawn, 1 to 10 | 1 |
| `DurationMs` | how long a play-once row emits; for `wave`, the time to reach the edge | 2000 |
| `Pattern` | `random` (anywhere in the circle), `ring` (evenly on the edge), `wave` (a ring growing outward) | `random` |
| `Scale` | multiplies the model's scale | 1 |
| `SoundID` | `SoundEntries.dbc` ID, once per spawn | none |

A row with an end event emits until it. Models sit at the height of the centre, so on slopes they can float or sink.
At most 32 emissions and barrages run at once.

#### BarrageEffects.csv

Effect type 17: a stream of missiles from the caster. They are visual only: damage still comes from the server.

| Column | Meaning | Empty |
|---|---|---|
| `ID`, `EffectNameID` | your id; the missile model | required |
| `Count` | shots of a play-once row, 1 to 50 | 8 |
| `IntervalMs` | time between shots, at least 30 | 120 |
| `Spread` | yards around the target or position where shots land; 0 = they home on the unit | 3 |
| `Speed` | yards per second; needed for a spell without flight time | the spell's |
| `MotionID`, `SoundID` | as in `Missiles.csv` | 0 |
| `LaunchAttachment`, `ImpactAttachment` | M2 attachments | default, 34 |
| `Slot` | what `MissileSlot` sees for these shots | 100 |

Each shot raises events 4, 5 and 6, so rows on those play per shot. A barrage row cannot sit on events 4 to 6.
A row with an end event fires until it.

#### Conditions.csv

Rows of one `ConditionID` with the same `ElseGroup` must all hold; any one group is enough. A `Spells.csv` row needs all of its
three condition IDs (0 = none).

| Column | Meaning | Empty |
|---|---|---|
| `ConditionID` | your ID | required |
| `Type` | see below | required |
| `Target` | `caster` or `target` (for an aura visual the target is its holder) | `caster` |
| `Value1`, `Value2` | what is tested, see below | |
| `Compare` | `>=`, `<=`, `>`, `<`, `=` for `aura` and `hp_pct` | `>=` |
| `Negate` | 1 inverts the test | 0 |
| `ElseGroup` | OR group | 0 |

| Type | `Value1` | `Value2` | True when |
|---|---|---|---|
| `aura` | spell ID | stack count (1) | the unit's stacks compare true; no aura counts as 0 |
| `hp_pct` | percent | | health compares true |
| `class` | class mask | | the unit's class is in the mask |
| `race` | race mask | | the unit's race is in the mask |
| `gender` | 0 male, 1 female | | |
| `relation` | `self`, `party`, `friend` or `enemy` | | the unit is that to you (`party` includes raid; you are also `friend`) |
| `item` | item entry | | a player is seen wearing it |
| `spell` | spell ID | | you know it (your own casts only) |

* A fact the client cannot know fails the row, with or without `Negate`.
* A listed spell with no passing row keeps its stock visual.
* The visual is chosen once per cast. Effects that last (aura, area, channel, zone) are re-checked about 7 times a second and
  swapped when another row wins, which replays that moment's rows.
* A stock aura visual already drawn is not removed if a condition starts passing later.

### Events, targets and attachments

**Events.**

| Target | Meaning |
|---|---|
| 1 | caster |
| 2 | target (on Cast: each unit hit) |
| 3 | the event's position; nothing happens if it has none |
| 4 | target, unless it is the caster |

Common pairs: precast `1;2`, cast `3;13`, impact `6;13`, aura `7;8`, ground area `9;10`, channel `11;12`, inside a zone `16;17`.
A position exists for ground-targeted precasts and casts, for missile impacts and for areas.
`MissileSlot` filters events 4, 5 and 6; empty means every missile.

**Kits.** A kit may have several rows; all play together. M2 attachments: 19 base, 20 head, 34 chest, 21 left hand, 22 right hand, 17 breath.

### Notes per effect

**Model (2).** With an end event the model stays until it, so use a looping model.

**Camera shake (3).** Runs once. With target 2 it starts once per unit hit.

**Sound (5).** A looping sound needs an end event, or it is not played.

**Animation (6).** With an end event it is held (use a looping animation). Movement and death take priority, and a held animation
does not show on a mounted unit. A suppressed spell with any type 6 row drops all of its stock animations.

**Procedure (1).** Acts on a unit, never on a position. Parameter meanings are read from the client code and are not yet tested.

| CharProc | Effect | Parameters (Zero, One, Two, Three) | Needs an end event |
|---|---|---|---|
| 0, 12 | chain or beam | as in `SpellVisualKit.dbc` | yes |
| 1 | tint | colour | yes |
| 6 | world lighting | colour, strength or time | no |
| 8 | weapon trail | colour, -, duration, alpha | no |
| 11 | freeze animation | time | yes |
| 13 | colour flash | colour, delay (s), duration (s) | no |
| 14 | transparency | alpha 0 to 1, -, fade (s) | yes |
| 15 | timed fade | alpha factor, type, end alpha, hold | no |
| 16 | mount transition | as in `SpellVisualKit.dbc` | yes |
| 17 | item visual | -, item ID | yes |

Colours are `0xRRGGBB` written as a decimal number. 9 (Blizzard) is not supported. One spell has one tint and one transparency per unit.

**Missiles.** The spell needs a speed above 0. All rows of a set launch together; the motion's `MissileCount` multiplies each row.
`MotionID` 0 flies straight. `LaunchAttachment` empty means the default launch point. The `Follow` columns take the values of
`SpellVisual.dbc`'s `MissileFollowGround` fields. Missiles leave at once, without waiting for the cast animation.

### Suppression

It covers the whole spell: stock models, sounds, shakes, procedures, ground art and missiles. Stock animations stay, unless the
spell has a type 6 row. List a triggered spell (25346) separately from its channel (25345). Trajectory (arcing, player-aimed)
casts keep their stock missile.

### Example

A projectile spell (Fireball, 90073):

```
Spells.csv      90073;500;0;1;0;0;0;random
Visuals.csv     500;100
Events.csv      500;1;2;1;1000;
                500;3;13;1;1001;
                500;6;13;2;1002;
KitEffects.csv  1000;2;1;21;1.0      model in the left hand while casting
                1000;6;51;;          precast animation
                1001;6;53;;          cast animation
                1002;2;3;34;1.0      impact model on the chest
                1002;5;900003;;      impact sound
Missiles.csv    100;0;2;0;900004;34;;;;;
```

## Listening

```cpp
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHooks.h"

static void OnSpellFx(spellfx::Event event, const spellfx::Context& c, void*) { /* ... */ }

spellfx::Subscribe(&OnSpellFx, nullptr);   // once, at start-up
```

Main thread only. There is no unsubscribe. These are native C++ hooks, not part of the DLL module API.

## Guarantees

* Every Start is followed by one End with the same `instance` and the same stored context, plus a `reason`.
  Keep what you create in a map keyed by `instance`, and remove it on the End.
* `Cast` and `Impact` have no End.
* `AreaHitStart` and `AreaHitEnd` arrive back to back.
* A repeat of a running Start (same spell) is ignored. Another spell in the same place (an aura slot) ends the old one as `Replaced`.
* A listener gets only events that happen after it subscribes.

## Context

| Field | Meaning |
|---|---|
| `spellId` | The spell that raised the event (a triggered spell has its own id). |
| `caster`, `target` | GUIDs; 0 = none or unknown. |
| `hasPosition`, `position` | A world position, when the event has one. |
| `durationMs` | `PrecastStart`: the cast time. |
| `missileIndex` | Which missile, for travel and missile impacts. |
| `hits`, `hitCount`, `misses`, `missCount` | `Cast` only; the arrays are valid during the callback. |
| `instance` | Pairs a Start with its End. |
| `reason` | End events: 1 Finished, 2 Interrupted, 3 Replaced, 4 Removed, 5 WorldLeave. |

## Events

| No. | Event | Raised from | `caster` / `target` | Notes |
|---|---|---|---|---|
| 1 | PrecastStart | `StartSpellCastVisuals` | caster / cast target | Only casts with a cast time. `durationMs`, `position` for a ground target. |
| 2 | PrecastEnd | `HandleSpellFailedOrGo`, `ClearSpellCastState` | as Start | `Finished` or `Interrupted`. |
| 3 | Cast | `PendingSpellCast::OnSpellGo` | caster / cast target | `hits`, `misses` (valid during the callback). Includes triggered spells. |
| 4 | TravelStart | `CMissile::FireMissiles` | caster / missile target | One per missile; `missileIndex`, launch `position`. |
| 5 | TravelEnd | `CMissile::ReachedTarget`, `DeleteSelf` | as Start | `Finished`, or `Removed`. A bounce starts a new one. |
| 6 | Impact | `ReachedTarget`; `OnSpellGo` if speed is 0 | caster / unit hit (0 = a place) | One per missile, or per unit hit. |
| 7 | AuraStart | `CGUnit_C::AddAuraEffect` | aura's creator / holder | One per aura slot. |
| 8 | AuraEnd | `CGUnit_C::RemoveAuraEffect` | as Start | |
| 9 | AreaStart | `CGDynamicObject_C::PostInit`, `Reenable` | caster / none | `position`. |
| 10 | AreaEnd | `CGDynamicObject_C::Disable` | as Start | |
| 11 | ChannelStart | `CGUnit_C::OnChannelSpellChanged` | caster / channel object | |
| 12 | ChannelEnd | same | as Start | |
| 13 | OneShot | not raised | | Placeholder. |
| 14 | AreaHitStart | `OnSpellGo` | caster / unit hit | Instant area spell (speed 0). One per unit per hit, so one per channel tick. |
| 15 | AreaHitEnd | at once after 14 | as Start | Same `instance`. |
| 16 | AreaAffectStart | `AddAuraEffect` | aura's creator / holder | The aura belongs to a zone spell. |
| 17 | AreaAffectEnd | `RemoveAuraEffect` | as Start | Left the zone, or it expired. |

Clean-up: unit death ends its precast and channel (`Interrupted`); a unit leaving view ends everything it owns (`Removed`);
leaving the world ends everything (`WorldLeave`). Missiles end by themselves.

### Events 14 to 17 are our own

Retail's meaning for them is unknown, so these are this client's definitions. Do not copy retail rows that use 14 to 17 without checking them.
In retail data 13 is an end value ("play once"). 18 to 24 are not raised.

* **Area spell** (14): one of the spell's effects has a radius and is not a zone aura. A spell with such an effect counts for every unit it hits.
* **Zone spell** (16): one effect is a persistent ground aura or an area aura (see `SpellFxArea.h`).
* 15 follows 14 at once: do not stop an effect on 15, let it play out.
* 16 comes with 7 for the same aura, under another `instance`. Use one or the other in a row, not both.
* 16 depends on the server putting an aura on each unit in the zone. A zone that only deals damage raises 14-like hits or nothing.
* The caster of an area aura holds it too, so also raises 16.

## Writing rows against these events

* **Triggered spells use their own id.** A channel's visuals go on the channel spell; its per-tick hits and missiles on the triggered spell.

| Spell | Channel or zone (events 11/12, 16/17) | Per tick (3, 6, 14) |
|---|---|---|
| Arcane Missiles | 25345 | 25346 (4 missiles) |
| Mind Flay | 48156 | 58381 |
| Mind Sear | 48045 | 49821 |
| Blizzard | 10 | 42208 |
| Consecration | 26573 | none: only the aura is reported |

* **Several missiles give several impacts**, one each. Decide per row whether an effect plays for each or once.
* **An area spell gives one Impact and one AreaHit per unit.** Place a single ground burst on `Cast` (3).
* **The caster can be among the units hit** (a channel spell with an effect on itself). Filter by target type where needed.
* **Zone ticks raise 14 too** (Blizzard), alongside the 16 the unit already has.

## Known limits

* **Travel events need a missile**: a stock one, or a row in `Missiles.csv` for a listed spell.
* `ChannelEnd` reports `Finished` for an interrupted channel too; only death and replacement differ.
* A new stack or a refresh of an aura raises nothing.
* A channel's target is the one at the start; a later change of channel object is not reported.
* A unit that comes into view already channelling or casting may not raise a Start.
* For other units the client may not report a cast that stopped. Give precast effects a time limit from `durationMs` too.
* A cast pushback raises nothing; `durationMs` is the original cast time.
* A spell reflected back to its caster raises no extra Impact for an instant spell.

## Log

`WXLSetup.ini`:

```ini
[Log]
Enabled=1
[SpellFx]
Log=1
```

Category `SPELLFX`: `number name spell inst caster target reason hits missile pos hasPosition x y z`.

## In-game check

| Do | Expect |
|---|---|
| Cast a spell with a cast time and a projectile | 1, 2 (reason 1), 3, 4, 5, 6 |
| Move during the cast | 1, 2 (reason 2), nothing else |
| Instant buff, then cancel it | 3, 6, 7, then 8 |
| Channel, then interrupt it | 11, then 12 (reason 1) |
| Persistent ground spell (Blizzard, Consecration) | 9, then 10 |
| A creature enters a ground area, then leaves | 7 and 16, then 8 and 17 |
| Instant area spell hits a unit | 3, 6, 14, 15 |
| Teleport while buffed | End events with reason 5 |

## Tested so far (from WXL.log)

* Seen and matching: 1 to 12, and 14 to 17. Missile sets, triggered channel spells, leaving view and leaving the world.
* 16/17 with a unit leaving early: Blizzard and Consecration.
* Not yet seen: a unit re-entering the same zone, area auras (paladin), unit death during a cast or channel, bouncing missiles.
