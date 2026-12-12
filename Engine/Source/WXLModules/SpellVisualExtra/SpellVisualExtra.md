# Spell visual extra (`wxl_spellvisualextra.dll`)

Draws **extra spell visual kits on the targets of a spell**, and **ghost effects on the units of a spell**, from sidecar files, without touching the DBCs. The client plays a spell's
visuals as *kits*: `SpellVisual.dbc` points to `SpellVisualKit.dbc` rows by moment (precast, cast, state ...), and each kit points to
`SpellVisualEffectName.dbc` rows that name a model and its scale. The client already draws a spell's own kits on its **caster** and
its impact kit on the targets. This module adds kits on the **targets** at moments the DBC has no column for.

## The sidecar: `SpellVisualExtra.csv`

Put it in `<client folder>\WXL\` (or beside the client executable). It is read again whenever it is saved, no restart needed, and **after every
loading screen** (see `ReloadOnLoad` below).

| Column | Kit drawn | When | Where |
|---|---|---|---|
| `ID` | | | a `SpellVisual.dbc` id (the `SpellVisualID` of the spell in `Spell.dbc`); every spell that uses that visual gets the row |
| `SpellID` | | | optional, the **last column**: a `Spell.dbc` id. The row is then about **that spell only** (leave `ID` empty); see below |
| `TargetPrecastKit` | looping | while the caster is precasting (the cast bar is filling); removed when the cast ends | on the target of the cast |
| `TargetCastKit` | once | when the spell goes off (`SMSG_SPELL_GO`) | on **every unit the spell hit** |
| `TargetChannelKit` | looping | while the caster channels; removed when the channel ends | on the target of the channel |
| `TargetPrecastAreaKit` | looping | while the caster is precasting; removed when the cast ends | on the target area (ground kit, see below) |
| `SecondProjectile` | | | optional: the `SpellVisual.dbc` id the second projectile is taken from (see "Second projectile") |
| `SecondImpactKit` | once | when the second projectile lands | optional: the `SpellVisualKit.dbc` id its impact plays |
| `SecondPrecastKit` | looping | while the caster is precasting, when the second projectile is also queued for that cast; removed when the cast ends | optional: on the **caster**, **instead of** the visual's own `PrecastKit`; empty = the visual's own precast kit plays |
| `SecondCastKit` | once | when the spell goes off, when the second projectile is also played | optional: on the **caster**, **instead of** the visual's own `CastKit`; empty = the visual's own cast kit plays |
| `SecondProjectileMotion` | (no kit) | the motion function the second projectile flies with | optional: a `SpellMissileMotion.dbc` id; empty or 0 = the first projectile's own motion function |
| `ProjectileFlags` | | | `0` both projectiles every time, `1` take turns, `2` pick at random |
| `CasterPrecastEffect` | looping | while the caster is precasting | a **visual effect** (see below) on the **caster** |
| `CasterCastEffect` | for its `DurationMs` | when the spell goes off | a visual effect on the **caster** |
| `CasterChannelEffect` | looping | while the caster channels | a visual effect on the **caster** |
| `CasterStateEffect` | looping | while a visible unit carries an aura of the spell | a visual effect on **whoever cast that aura** |
| `TargetPrecastEffect` | looping | while the caster is precasting | a visual effect on the **target of the cast** |
| `TargetCastEffect` | for its `DurationMs` | when the spell goes off | a visual effect on **every unit the spell hit** |
| `TargetChannelEffect` | looping | while the caster channels | a visual effect on the **target of the channel** |
| `TargetStateEffect` | looping | while the unit carries an aura of the spell | a visual effect on **the unit that has the aura** |

Each kit column holds a `SpellVisualKit.dbc` id; **0 or empty means no kit**. A row whose kit columns are all empty is ignored.
The file may have a header line (names in any order and any case, `Target_Precast_Kit` works too) or none (then the order is the one
above). The separator is `;`, `,` or a tab, taken from the first line. Lines starting with `#` or `//` and empty lines are skipped.
Numbers are decimal or `0x` hex. A bad cell is read as "no kit" and a bad row is skipped; each one is named in `WXL.log` with its line
number. A kit id that `SpellVisualKit.dbc` does not have is logged once and draws nothing.

The row of a spell is found in this order: the row with the spell's own id in `SpellID`, if there is one; else its SpellVisual ids: `Spell.dbc` keeps two
(`SpellVisualID[0]`, `[1]`) and the first one that has a row in the sidecar is used. A spell with a row of its own uses **only that row**: it is not mixed with the row of
its visual, so the columns you leave empty in it stay empty for that spell. That is how one spell out of many that share a visual (the ranks of a spell, copies) gets a
look of its own, while the others keep the row of the visual. A `SpellID` row has the kits and the effects; the **second projectile columns are not used in it** (the client
launches projectiles by SpellVisual id, so they stay in `ID` rows) and are named in `WXL.log` when they are filled in. A `SpellID` row with nothing in it is ignored, like any
other row (it does not switch the visual's row off for that spell), and a spell listed twice takes the later row.

```csv
ID;TargetPrecastKit;TargetCastKit;TargetChannelKit;TargetPrecastAreaKit
100001;5001;5002;0;0
100002;0;0;5003;0
100003;0;0;0;5004
```

### Who is "the target"

* **Precast**: the unit the cast is aimed at. A cast with no target at all (a self buff, an aura around the caster) is aimed at the
  caster, so the kit is drawn on the caster. A ground-targeted cast (Blizzard, Flamestrike) has no unit target: no unit kit.
* **Cast**: the units in the spell-go packet's hit list, at most `MaxTargets` (16) per cast. Units the spell missed get nothing.
* **Channel**: the channel's target object. It follows the target if it changes; nothing is drawn for a channel without one.
* **Target area**: the ground point of the cast if it has one; else the spot where the target unit stands when the precast begins; else
  around the caster. The kit is placed once and does not follow a moving target.

All casters are looked at: the active player, other players, NPCs. `Own` and `Others` choose which.

### The target area kit

It is drawn like the area kit of a dynamic object (Blizzard, Consecration, Death and Decay): a **world effect** placed on the ground.
Use a kit whose **world effect** (`WorldEffect`) or **base effect** column is set. When the spell has an area radius, every ground effect
of the kit is **scaled to cover that radius**, exactly as a dynamic object is: the model is scaled by `radius / the model's own bounding
radius` (or `radius / AreaEffectSize` of the effect name if the model has none), times the effect name's `Scale`. Without a radius the model
is drawn at the `Scale` of the effect name. Effects of the kit that
attach to a unit's bones (head, chest, hands, weapons) would attach to the caster; leave those columns empty in an area kit.

### What a kit may contain

The module plays the kit with the client's own kit player, so models, scales, attachments, particles, **sounds and camera shakes** are
the ones the DBCs say. One thing is left out on purpose: the kit's **animation ids** (`StartAnimID`, `AnimID`) are never played, because
they are the caster's cast animations and would otherwise be played by every target.

## Second projectile

A spell can shoot **two different projectiles**. `Spell.dbc` keeps two `SpellVisualID`s; the client uses the first as the spell's visual
(and the second only in place of it when its violence setting is below 2), so the second one is normally unused. With the six
projectile columns a spell visual opts in to a second projectile:

* **The second projectile** is the visual named in `SecondProjectile`; if that cell is empty, the spell's own second `SpellVisualID` from
  `Spell.dbc`. Its model, path, attachment, offsets, motion, sound and speed come from that `SpellVisual.dbc` row, exactly as for a first
  projectile. **If there is no second visual in either place, the spell goes off as the client always did.**
* **Its impact kit** is `SecondImpactKit` if given, else the impact kits of that visual row (`CasterImpactKit`, `TargetImpactKit`,
  `ImpactKit`), the way the client picks them for any projectile. The first projectile keeps the impact kits of the spell's own visual.
  The second visual's state kit and impact area kit play when its projectile lands too.
* **`ProjectileFlags`** says which projectile goes each time the spell goes off:

  | Value | Behaviour |
  |---|---|
  | `0` | both projectiles, and both impact kits, at the same time |
  | `1` | **alternate**: the first projectile (and its impact kit) the first time, the second the next time, and so on. The turns are counted per caster and spell, and start again when the world is left |
  | `2` | **random**: one of the two, picked at random each time |

  The flags are a bit set for later additions; `1` and `2` together act as `2`. An empty `ProjectileFlags` cell with no other projectile
  cell leaves the row alone: **a spell visual only gets a second projectile when at least one of the six cells is filled in** (a `0`
  counts), so a spell that has something in its second `SpellVisualID` for other reasons is not changed by a row that only has kits.
* **`SecondProjectileMotion`** is the id of the motion function (`SpellMissileMotion.dbc`, what the `Missile Motion` column of a `SpellVisual.dbc`
  row names) the second projectile flies with: the path it takes, and how many missiles it launches when the motion record says more than one. **Empty
  or 0: the second projectile flies with the same motion function as the first projectile**, the missile motion of the spell's first visual, even when
  the `SecondProjectile` visual has a motion function of its own (name it here to use it). An id that `SpellMissileMotion.dbc` does not have is logged
  and treated as 0. Only the second projectile is affected; the first one always uses its own visual's motion.
* **`SecondPrecastKit` and `SecondCastKit`** are the precast and cast kits used when the second projectile is played. They are played on the
  **caster**, exactly where the visual's `PrecastKit` and `CastKit` play, **in their place**, and only when the second projectile is also queued
  for that cast. **If the cell is empty (or 0), the regular `PrecastKit` / `CastKit` of the spell's visual plays as always, even when the second
  projectile is used.** Each of the two falls back on its own: a row can give only a `SecondCastKit` and keep the regular precast kit.

  | `ProjectileFlags` | the second kit replaces the regular one on |
  |---|---|
  | `0` | every cast (both projectiles go) |
  | `1` | only the casts where it is the second projectile's turn; the other casts play the regular kits |
  | `2` | only the casts where the random pick is the second projectile; the other casts play the regular kits |

  The choice is made **when the cast begins**, so the precast kit and the projectile always agree (the turn of an alternating spell is counted
  when the spell goes off, so a cast that is interrupted does not use it up). The precast kit loops for as long as the cast bar runs and is taken
  off like the regular precast kit when the cast ends, stops or goes off; the cast kit plays once when the spell goes off. A spell that goes off
  with no cast bar (an instant) has no precast, so only the cast kit applies. A kit id that `SpellVisualKit.dbc` does not have is logged and
  treated as empty, so the regular kit plays. **The kit that plays also decides the caster's cast animation**: its `StartAnimID` / `AnimID` are
  played as the precast animation, and with `[Animation] ScalePrecastToCastTime=1` that animation is scaled to the cast time (haste included,
  `PrecastMinSpeed` / `PrecastMaxSpeed` and `LoopShorterAnimations` apply) exactly as it is for the visual's own precast kit. A cast that plays the
  regular kit is unchanged.

Which spells it applies to: spells with a flying projectile (a speed above 0), and spells with no flight (speed 0), where only the impact
kits are chosen the same way. Casts that follow a trajectory and spells with the launch variant of attribute `ExD 0x40000` keep the
client's own single launch (and play no `SecondCastKit`; give them no `SecondPrecastKit` either). The projectile held during the precast is the first visual's.
The second visual's own precast and cast kits (the `PrecastKit` and `CastKit` columns of its `SpellVisual.dbc` row) are not played: the caster
plays the first visual's, or `SecondPrecastKit` / `SecondCastKit` from the CSV in their place when the second projectile is queued; the second
visual contributes its projectile, impact and state/area kits. A ranged weapon's ammo model
goes with the first projectile, or with the second one when only that is shot.

A **reduced violence** setting (below 2) makes the client use the spell's second `SpellVisualID` as the spell's visual, so it is then not
a second projectile; a `SecondProjectile` named in the CSV still is. The same goes for `SecondPrecastKit` and `SecondCastKit`: they follow the CSV's second
projectile, not the client's choice of visual.

```csv
ID;TargetCastKit;SecondProjectile;SecondImpactKit;SecondPrecastKit;SecondCastKit;SecondProjectileMotion;ProjectileFlags
100001;0;;;;;;1
100002;0;100050;5100;;;;0
100003;0;;5200;;;;2
100004;0;;;5300;5301;;1
100005;0;;;;;4400;0
```

The last row makes the spell's two projectiles fly together, the second one with motion function 4400. The row before it makes the spell's two projectiles take turns, and on the casts where the second one goes the caster plays kit 5300 during the
precast and kit 5301 when the spell goes off, instead of the visual's own precast and cast kits. On the other casts, and for any of the two
kits left empty, the visual's own kit plays.

## Visual effects: `VisualEffectsExtra.csv`

The eight `...Effect` columns do not name a kit but a **visual effect** from a second sidecar, `<client folder>\WXL\VisualEffectsExtra.csv`
(`[SpellVisualExtra] EffectsFile` changes the name; read again whenever it is saved). It is a library: one effect is defined once and any
spell visual can use it at any moment, so a look is tuned in one place. An effect turns the model of the unit it is on into a **ghost**:
translucent, in one color, with an unlit sheen on its edges, fading toward the bottom. The drawing is done by the `wxl_ghost` module
(`Engine/Source/WXLModules/Ghost/README.md`); this module only says which unit has which effect, and when.

| Column | Meaning |
|---|---|
| `ID` | The id the `...Effect` columns use (a whole number above 0). |
| `StateTransparency` | The opacity of the model once ramped up, in percent (1 to 100). Empty or 0 = 100. |
| `AlphaRampUp` | The percent of the model's height, from the bottom, over which the opacity rises from 0 to `StateTransparency`: the lower part of the model is the more transparent. Empty or 0 = no ramp, one opacity all over. |
| `Color` | A `ParticleColor.dbc` id: the color the grayscale texture is tinted with, and the color of the sheen too, unless `FresnelColor` gives it its own. **Empty or 0 = no color: the model keeps its own colors** (no grayscale, no tint); the transparency, the ramp and the sheen are the effect's all the same, and the sheen is white unless `FresnelColor` gives it a color. |
| `ColorLevel` | Which color of the row: 0 start, 1 middle, 2 end. Empty = 0. **`-1` makes the color shift:** it goes through the three levels over time, 0 -> 1 -> 2 -> back to 0, blending from each to the next, round and round (see `ColorShiftTime`). |
| `ColorSlot` | Optional: which of the row's three color slots (0 to 2). Empty = 0. A `ParticleColor.dbc` row holds three slots, each with a start, middle and end color. |
| `ColorShiftTime` | With `ColorLevel` -1: the time of a **whole round** 0 -> 1 -> 2 -> 0, in milliseconds; each of the three legs takes a third of it. Counted from when the effect begins on the unit (it starts on the start color). Needed for -1 (without it the level is read as 0); ignored for a fixed level. |
| `EffectType` | `0` (or empty): the ghost, with no sheen. `1`: plus the Fresnel sheen, an unlit glow on the polygons that turn away from the camera, at the edges of the model. |
| `FresnelColor` | A `ParticleColor.dbc` id: the color of the sheen, apart from `Color` (the tint of the model). Empty or 0 = the default sheen color, the tint half way to white (as before). |
| `FresnelColorLevel` | Which color of the `FresnelColor` row: 0 start, 1 middle, 2 end. Empty = 0. `-1` makes the sheen's color shift through the three, as `ColorLevel` does (see `FresnelColorShiftTime`). |
| `FresnelColorSlot` | Optional: which of the row's three color slots (0 to 2). Empty = 0. |
| `FresnelColorShiftTime` | With `FresnelColorLevel` -1: the time of a whole round of the sheen's color, in milliseconds, counted from when the effect begins. Independent of `ColorShiftTime`. |
| `FresnelPower` | How tight the sheen hugs the edges (higher = thinner). Empty = `[Ghost] FresnelPower` (3.0). |
| `FresnelIntensity` | How bright the sheen is. Empty = `[Ghost] FresnelIntensity` (1.5). |
| `FadeMs` | The effect fades in over this time when it starts and out when it ends. Empty = no fade. |
| `DurationMs` | For a **cast** effect (which has no natural end): how long it lasts. Empty = 3000. The other moments last as long as the cast, channel or aura. |
| `KeepModel` | `0`: the effect **replaces** the unit's model, so what is faded (the ramp from the bottom, the fade in and out) is see-through. `1`: the normal model **stays** and the effect is blended over it, so what is faded shows the normal look. Empty = `[Ghost] KeepModel` (1). `3`: as `1`, and the model underneath **follows the effect**: it takes the same `StateTransparency` and `AlphaRampUp`, applied gradually as the effect fades in (`FadeMs`) and returned gradually to its normal look as it fades out. While one effect hands over to another and the two disagree, the normal model is hidden for as long as one of them replaces it. `2` is not assigned. For `3` the module draws the model itself (the client's draw is stopped), with its texture only: the client's own lighting is not applied to it while the effect is on. |
| `ApplicationPoint` | The last column (it was `MountOnly`, a name that is still read: `1` means the same). A **bitmask** of where on the unit the effect is. `0` or empty: the **whole unit**, as usual: mount, rider, gear and everything attached. Otherwise only the parts whose bits are set, added together: `1` the **mount**; `2` the **body** of the character plus its **armor models** (belt buckle, collections, helms and shoulders); `4` the **main-hand** and **two-handed** weapon models; `8` the **off-hand weapon**; `16` the **ranged** weapon; `32` the **shield**; `64` the **quiver** or ammo model; `2147483648` (bit 31, the last) **every other model** of the unit's tree (a pet's, an unknown attachment's), which only that bit or an effect of the whole unit reaches. A shield used to be part of `8`: `40` is both. So `20` puts the effect on the main hand and the ranged weapon, `18` on the body, its armor and the ranged weapon, `1` on the mount alone. A bit that is not assigned is dropped (and named in `WXL.log`). On the parts it names the effect **has priority** over the unit's other effects: it takes its share first (as it fades in, `FadeMs`) and the other effects get what is left, whenever they started, and the part goes back to them as it fades out. The parts it does not name keep their own effects, and so do other units. Does nothing while none of its parts is there (it waits, and shows when the unit mounts, or the weapon is held). Among effects that have an application point, the newest comes first on a part they share, as ordinary effects do among themselves. |
| `OverlayTexture` | A `.blp` the client can open (up to 95 characters). With `TextureMode` 1, the texture that **takes the place of the model's own environment maps** (the shiny, metal or glass look a model gets from a texture read by the direction its surface faces; the client marks such a texture unit in the batch's shader id). Nothing is laid over the model: on a batch that has an environment map the effect's texture is read in its place, by the direction the surface faces (view-space normal, as a sphere map is) and moved by the scroll columns. In the effect's shell: a batch whose first texture is an environment map uses the effect's texture as its texture (grayscale and tint as always, `OverlayIntensity` as its brightness); one whose second texture is an environment map gets the effect's texture added to the shell's color. With `KeepModel` 3 the model underneath has it as its first-texture environment map, and with `KeepModel` 1 the client's own draw of the batch uses it too. **A batch with no environment map is not touched**, so a model without one shows no texture at all (`TextureMode` 0 instead adds the texture as a layer of the effect on every surface batch; see `TextureMode`). The model needs normals. A file that cannot be opened is named in `WXL.log` and the model keeps its own environment maps. Empty = none. |
| `OverlayIntensity` | How bright the swapped texture is: `1` or empty = as in the file, `0.5` half, `2` twice; it fades in and out with the effect (in the shell and in the model underneath; the client's own draw cannot be dimmed). Up to 100. |
| `OverlayScrollX`, `OverlayScrollY` | The swapped texture moves over the surface, in **texture lengths per second**: `0.25` = a quarter of the texture each second, `-0.5` = half a texture per second the other way. The texture wraps. Empty = still. Either sign, up to ±100. The movement starts when the effect does. |
| `TextureMode` | What the overlay texture does. `0` or empty: it is an **additive layer** of the effect on every surface batch (not on an additive one), read by the direction the surface faces: added to the shell's color, so the fresnel rim brightens it too, with the texture's own alpha multiplying what it adds (a wispy texture with transparent parts only brightens where it is opaque); the model's own environment maps, the client's own draw and the model underneath are left alone. `1`: it **takes the place of the model's own environment maps** (see `OverlayTexture`; with `KeepModel` 1 the client's own draw uses it too). This replaces the `[Ghost] OverlayMode` and `EnvSwapModel` keys of `WXLSetup.ini`, which are no longer read. |

The colors (`Color`, `FresnelColor`) are looked up in `ParticleColor.dbc`. The client has not loaded it yet when the module starts, so a color that is not found is tried again, quietly, once a second for a minute; if it is still missing then, `WXL.log` says which one. (Reading the file again after an edit or a loading screen looks the colors up at once and says what is missing.)

**Shifting colors.** With `ColorLevel` (or `FresnelColorLevel`) at -1 the effect's color is not one level of the `ParticleColor.dbc` row but all three, which the core
blends between over time: level 0 to level 1 to level 2 and back to level 0, a whole round taking `ColorShiftTime` (`FresnelColorShiftTime`) milliseconds, each leg a
third of it, the red, green and blue channels moving in a straight line from one color to the next. A round begins on level 0 when the effect begins on the unit
(a second effect that takes over starts its own round), and the color is worked out again every frame. The tint and the sheen shift independently, each with its own time. A
sheen with no `FresnelColor` follows the tint, shifting or not. A level the row does not have takes the start color. `-1` with no shift time, or with no `Color`
(`FresnelColor`) to shift, is read as level 0 and said in `WXL.log`.

The file reads like `SpellVisualExtra.csv`: a header in any order (or none, then the order above), `;` `,` or a tab, `#` and `//` comments, decimal
or `0x` numbers; a bad cell is read as empty and named in `WXL.log`; `FresnelPower` and `FresnelIntensity` are plain decimal numbers (`1.5`). Values out
of range are brought back (and said). A row of `SpellVisualExtra.csv` is kept when any of its kit, projectile **or effect** cells is filled in.

**Who gets it.** `Caster...` is the casting unit; `Target...` is the unit the same-named kit goes on (the cast's target, every unit hit, the channel's
target). The effect applies to the **whole unit**, its model tree: a mounted player's mount, rider and gear all become the ghost (an effect with an `ApplicationPoint` is only on the parts it names). The two `State` columns
follow **auras**: every visible unit with an aura of the spell gets `TargetStateEffect`, and whoever cast that aura gets `CasterStateEffect` for as
long as some visible unit still has it (looked at four times a second; the auras of units that are not visible are not known to the client).
**Several effects on one unit:** the one that started last shows, and the one before it comes back when that ends; effects do not blend. A unit
has one ghost state at a time. **Effects with an `ApplicationPoint`** are a second kind on the same unit: on the parts they name (mount, body and armor, main hand, off hand, ranged) they show ahead of the ordinary ones, newest first (the ordinary ones come back on those parts when they end), and on the other parts the unit shows its newest ordinary effect, as if there were no effect with an application point at all. An
effect that ends is not kept waiting for one of the other kind to fade in, nor for one with an application point that shares no part with it. `Own`, `Others`, `Enabled` and `MaxTargets` apply as for the kits (`Own` and `Others` not to the `State` columns).

An unknown effect id (not in `VisualEffectsExtra.csv`) draws nothing and is logged. `[SpellVisualExtra] Effects=0` turns all the effects off.

## Settings (`WXL\WXLSetup.ini`)

```ini
[SpellVisualExtra]
Enabled=1            ; 0 = draw nothing (the sidecar is still read)
File=SpellVisualExtra.csv
Own=1                ; the active player's casts
Others=1             ; every other visible unit's casts
Precast=1            ; TargetPrecastKit
Cast=1               ; TargetCastKit
Channel=1            ; TargetChannelKit
Area=1               ; TargetPrecastAreaKit
PollMs=33            ; how often the casting units are looked at
MaxEffects=64        ; looping kits drawn at the same time; more are skipped (logged)
MaxTargets=16        ; units one cast's cast kit is drawn on
Effects=1             ; 0 = no visual effects (the eight ...Effect columns and VisualEffectsExtra.csv)
EffectsFile=VisualEffectsExtra.csv
ReloadOnLoad=1        ; 1 = both sidecars (SpellVisualExtra.csv and VisualEffectsExtra.csv) are read again on the first frame after every loading screen
Projectiles=1         ; 0 = no second projectiles (the spells go off as the client always did)
BirthAnimation=1     ; 1 = a looping kit's models play their birth animation, then hold or stand on a loop; 0 = they just stand
DecayOnClear=1       ; 1 = a kit's model plays its decay animation when the kit is taken off; 0 = it vanishes at once
Debug=0              ; 1 = log what is decided and what the client answered, and which projectile goes (see "When a kit does not show")
```

Saved while the client runs, the ini is read again. **After a loading screen** (a map change, a teleport, a login, the return from the character screen) the module
also reads both sidecars again, whether or not their time stamps changed: the client clears its spell visuals as the world is torn down, and the first frame of the
next world is the module's cue. Edit the CSVs while the loading screen is up, or in another window and walk through a portal, and the new rows are in the next
world; nothing has to be saved "again" for it to count. The log says `after a loading screen: ... are read again`. `ReloadOnLoad=0` keeps the old behavior (only
a changed file is read again, looked at once a second). The reload drops nothing that was running, because the world's effects are gone with the world. With no sidecar, or an empty one, the module costs one comparison per frame.
Everything is logged under the category `SVX` (WXL.log is itself opt-in: `[Log] Enabled=1`).

## Things to know

* A cast's precast is **while its cast bar runs**: the kits come off when the bar's end time passes (the client can keep a unit's
  casting spell set a little longer), when the cast is stopped or goes off, or when the client drops the cast's targets. A pushback does
  not restart the kits. The same goes for a channel and its end time.
* **Birth, hold, decay.** A looping kit's models (precast, channel and ground kits) are animated the way the client animates a spell's
  own effects: the **birth** animation (sequence 127) first if the model has one, then its **hold** (158) or, without one, its **stand**
  (0) on a loop, then the **decay** (159) when the kit is taken off (see below). Whatever the model lacks is skipped. `BirthAnimation=0`
  makes the models start straight on their hold or stand. A one-shot kit (`TargetCastKit`) plays as the client plays it, without the birth.
* **Decay animations.** When a looping kit is taken off (the cast bar ends, the channel ends, the target changes), a model that has a decay
  animation (sequence 159 in the M2) plays it and goes when it ends, the way the client ends a spell's effects when its aura fades; a model
  without one goes at once. `DecayOnClear=0` makes every kit vanish at once. A one-shot kit (`TargetCastKit`) is not taken off: it ends
  by itself, with its decay animation if it has one.
* A kit's **character procedures** (the `CharProc` columns of `SpellVisualKit.dbc`: a tint, an alpha fade ...) live on the unit, apart
  from its effects. They are released with the kit, by spell id as the client does it, so if the client itself tints or fades that unit
  for the same spell, that goes too. A flash and a sheathe change a spell's attributes ask for are not undone: they end by themselves.
* The first time a kit is played the log says what it holds (`SpellVisualKit N holds: effect names ... character procedures ...`).
* The looping kits are taken off by **kit id and spell id**: the module removes the effects of that kit that belong to that spell from
  that unit. A kit that the client itself plays for the same spell on the same unit would be removed with it, so use a kit of your own.
* The cast kit starts when the client handles the spell-go packet, not when a missile lands.
* The precast and area kits start once the client knows the cast's targets (a poll or two after the cast starts).
* When the world is left (loading screen, logout) the module forgets what it played: the effects are gone with their objects.
* A fault inside the client's kit code is caught, logged and the kit is skipped; a fault inside the module itself switches it off for
  the session (logged).

## When a kit does not show

Set `[SpellVisualExtra] Debug=1` and cast the spell; `WXL.log` (`[Log] Enabled=1`) then has `SVX` lines that follow the cast:
`precast begins`, `targets: flags ... object ... ground point ...` (what the client knows of the cast), the area found, and for each
kit `play kit N ...: handed to the client` or `REFUSED` with the reason on the line before. Typical causes:

* **No `SVX` line for the spell at all**: the sidecar has no row for the spell's SpellVisual ids (check `ID` against `SpellVisualID` in
  `Spell.dbc`), the kit column is empty, or the switch for that moment (`Precast`, `Area` ...) is 0.
* **`was played but created no effect on the ground`**: the kit has no world effect (or base effect) in `SpellVisualKit.dbc`, or its
  effect name has no model. A ground kit is placed with those only; head, chest and hand effects are not placed on the ground.
* **`target area NOT FOUND`**: the cast has no ground point and the client has no position for its target.
* **`the client does not know the cast's targets yet`** repeating until the cast ends: the cast has no pending data (some casts of
  other units); the precast and area kits need it.
* **`kit ... is not in SpellVisualKit.dbc`**: the id is wrong for this client's DBC.

## How it fits the client

The visual effects use nine more members (`ghostSetEffects`, `ghostApply`, `ghostRelease`, `ghostParticleColor`, `ghostAuraHolders` and the ones the renderer
module uses), implemented in `Engine/Source/WXLApi/GhostHost.cpp` over the engine-free `GhostTable.h`. `Tools/WxlModuleTest/run_ghost_tests.sh` tests the
table and the effect library's parser; the module test covers the eight moments.

The module is a DLL built against `Engine/Source/WXL/Sdk` only. It reads what the spell area module reads (`spellAreaCasters`,
`spellAreaPendingCast`, `spellAreaEffects`, `spellAreaObjectPose`) and uses six more members of the API table
(`spellVisualIds`, `spellVisualKitExists`, `spellVisualPlayKit`, `spellVisualClearKit`, `spellVisualGoEvents`, `setSpellVisualTicker`),
implemented in `Engine/Source/WXLApi/SpellVisualHost.cpp`. The core calls the module's tick once per frame from `SpellVisualsTick`,
and notes the units hit by a spell in `PendingSpellCast::OnSpellGo`. `Tools/WxlModuleTest/run_spell_visual_extra_tests.sh` builds the
module and tests it off Windows against a fake core.
