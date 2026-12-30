# Spell FX hooks

The client reports the moments of a spell's life as events, numbered as retail's `SpellVisualEvent.StartEvent / EndEvent`. The hooks only report.
They draw nothing and change no native behaviour; the native visuals still play.

## Files

| File | What it is |
|---|---|
| `SpellFxHub.h` | Events, context, start/end pairing, listeners. No engine headers. |
| `SpellFxHooks.h/.cpp` | The functions the client calls, `Subscribe`, and the log listener. |
| `Tools/WxlModuleTest/run_spellfx_tests.sh` | Tests the hub off the client. |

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
* A repeat of a running Start (same spell) is ignored. Another spell in the same place (an aura slot) ends the old one as `Replaced`.
* A listener gets only events that happen after it subscribes.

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

## Known limits

* **Missiles come from the native visual.** A spell with a speed but no native missile raises no TravelStart, TravelEnd or Impact.
  Your sidecar system needs a native missile on such spells, or must launch its own later.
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

Category `SPELLFX`: `number name spell inst caster target reason hits missile`.

## In-game check

| Do | Expect |
|---|---|
| Cast a spell with a cast time and a projectile | 1, 2 (reason 1), 3, 4, 5, 6 |
| Move during the cast | 1, 2 (reason 2), nothing else |
| Instant buff, then cancel it | 3, 6, 7, then 8 |
| Channel, then interrupt it | 11, then 12 |
| Persistent ground spell (Blizzard, Consecration) | 9, then 10 |
| Teleport while buffed | End events with reason 5 |
