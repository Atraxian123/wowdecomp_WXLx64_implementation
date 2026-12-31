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
| `Tools/WxlModuleTest/run_spellfx_tests.sh` | Tests the hub off the client. |

## The dispatcher

Copy the `SpellFx` folder (at the repository root) next to the client's exe. It is read once, at first use: restart to reload.

`WXLSetup.ini`:

```ini
[SpellFx]
Enabled=1         ; 0 = no dispatcher
SuppressStock=1   ; 0 = stock visuals and missiles stay, yours play on top
Folder=SpellFx
```

| File | Columns |
|---|---|
| `Spells.csv` | `SpellID;VisualID;Priority;Weight;ConditionID1;ConditionID2;ConditionID3;PickMode` |
| `Visuals.csv` | `VisualID;MissileSetID` |
| `Events.csv` | `VisualID;StartEvent;EndEvent;Target;KitID;MissileSlot` |
| `KitEffects.csv` | `KitID;EffectType;Ref;Attachment;Scale` |
| `EffectNames.csv` | `EffectNameID;ModelPath;Scale` |
| `Missiles.csv` | `MissileSetID;Slot;EffectNameID;MotionID;SoundID;ImpactAttachment` |
| `Conditions.csv` | placeholder, not read |

* **Choosing a visual:** all three conditions of a row must hold. Conditions are not written yet, so a row with any non-zero ID is never chosen.
  Among the rest the highest `Priority` wins; ties go by `PickMode` (`random` by `Weight`, or `alternate`). The choice is made at precast, or at cast.
* **Effect types:** 2 (model) and 5 (sound). Others are ignored.
* **Targets:** 1 caster, 2 target (each unit hit on Cast), 3 position, 4 target but not caster. 5 is not supported.
* **EndEvent** 0, 13 or 15 plays once. Anything else keeps the effect until that event. A looping sound needs such an end event.
* **Suppression** covers the whole spell: stock models, sounds, shakes, chain effects, ground art and missiles. Stock animations stay.
  List a triggered spell (25346) separately from its channel (25345).
* **Missiles** need a spell speed above 0. `MotionID` 0 flies straight; the motion's `MissileCount` multiplies the row. They leave at once,
  without waiting for the cast animation's release point. The launch point is the client's default for the caster.
* **Not covered:** trajectory (arcing, player-aimed) casts keep their stock missile, without its kits.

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
