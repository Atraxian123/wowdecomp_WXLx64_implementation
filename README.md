# Personal notes
This is fork of the decompiled made for personal enjoyment, left open for other people who want to get a 64 bits compiled client with some WXL modules ported in.
Most of the implementation was made by Claude, so there might be a whole lot of spaghetti code in there.

NOTE THAT THIS IS TO BE COMPILED AS 64 BITS

Modules ported and credits:
- WXL 1.1 core API and Modern m2 (credits: iThorgrim https://github.com/iThorgrim and the rest of he people working on WXL)
- Equip Extension by .CSV (credits: https://github.com/Morfium-G For the original wxl-equipextension module, https://github.com/Furioz420 For the original .csv implementation,Myself)
- WXL Outlines (credits: https://github.com/WarcraftXL-Extensions/wxl-unit-outline)
- Modern Water (credits: https://github.com/jealous-sound/coa-vfog and https://github.com/manatactical/wxl-modern-water)
- Physics Engine (credits: https://github.com/TheDaveCalaz/wxl-equip-plus and Domino Physics Engine (couldn't find a link, sorry))

Additional things:
- Spell AoE indicators (WIP, but serviceable at the moment)
- Extra spell visuals through a `SpellVisualExtra.csv` sidecar (module `wxl_spellvisualextra.dll`): per SpellVisual.dbc id, SpellVisualKit.dbc kits drawn on the targets while the caster precasts, when the spell goes off, while it channels, and on the target area during the precast, plus an optional second projectile per spell (both at once, by turns, or at random) with its own impact, precast and cast kits, and ghost effects (a library of looks in `VisualEffectsExtra.csv`, drawn by `wxl_ghost.dll`: translucent, monochrome, an unlit sheen on the edges, fading toward the bottom) put on the caster, the targets or the units with an aura at each of those moments. See `Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md` and the implementation notes below
- Item model physics through individual .phy2 files (you can extract .phy2 files by using this extractor https://github.com/Atraxian123/WoW_Phys_Extractor_Phy2 on unconverted RETAIL models and placing them in thesame folder as the converted model)
- Physics override by item or creature display ID
- configurable items physics through WXLSettings.ini
- underwater physics and buoyancy (while underwater, models behave with different physics constants)
- native .png file compatibility (client will look for .blp, then fallback to .png, then to .tgs before giving a green texture)
- native DXT5 .blp files compatibility for equipment skind instead of just paletted
- automatic construction of "bakednpctextures" for npcs that use character models, but have no linked bakednpctexture in their creaturedisplayidextra.dbc
- outlines for quest targets, tracked npcs and tracked objects
- opt-in for most of the modules
- solved some crashes with overflowing of native m2 models materials that happened on 64 bits client.
- mounts choosing flight animations from the mountflight animation ids before falling back to swimming animations.
- Multitextured particles support (requires you to extract the .csv listing the particles emitter's textures, the extractor is included in this repository, tools folder)
- Multitextured ribbons support (data is already present in retroported modern .m2, so no extractor needed)
- NOTE: Extractors are compatible with python 2.6
- WXL module system: features are DLLs in `WXL\Modules`, switched on and tuned from `WXL\WXLSetup.ini`, and most of the ini is re-read when saved. A `wxl` console command lists, changes (for the session) and saves the keys
- Modern water module (`wxl_water.dll`) with its own `wxl-modern-water.ini`
- Modern M2 (`MD21`) models through `wxl_modernm2.dll`, with textures named by a `listfile.csv` (`wxl_listfile.dll`)
- Spell AoE options beyond the basics: enemies-only, instant and triggered spells with a fade, cone angles and custom cone attributes, chain jump radius from the server's table, outline thickness
- Physics: global multipliers, per-display override CSV, underwater `Buoyancy` that follows how deep the unit is in the water
- Particle and ribbon multi-texture blend modes (multiply / add) with sliding and rotating layers
- Precast kit effect animations scaled to the cast time
- WMO fixes and options: shader 23 layer blending with outdoor lighting, `_csN` group clusters, deferred blended batches, culling switches, doodad list fix
- View distance and distance fog CVars with an in-game options addon
- Patch archives with longer names (`patch-<1-3 digits or letters>.MPQ`)

all configuration files are in the <root>/WXL folder; the settings of every feature below are keys of `WXL\WXLSetup.ini` (see "Configuration reference" further down)

KNOWN ISSUES:
- Otlines now fail to show instead of completely screwing up the image when they fail to render after loading screens
- Sometimes it crashes when exiting the game. Cause unknown, it might be because I filled my client with gigabites of random patches.

## Configuration reference (`WXL\WXLSetup.ini`)

Every feature below is switched on, tuned and (where it makes sense) reloaded through **`<client folder>\WXL\WXLSetup.ini`**
(a ready-made template is in `Example config files/WXLSetup.ini`). Nothing is on unless it says so: most modules are opt-in, and a
missing file, section or key simply gives the default shown in the tables.

### The ini and the `wxl` console command

* **Where the file is.** `WXL\WXLSetup.ini` beside the client executable. It used to be called `WXLExtendedEquipment.ini` and sit next to
  the executable: the rename and the move to the `WXL` folder are part of the patches, and a copy left beside the executable is still read
  when there is none in `WXL`. The environment variable `WXL_INI` names another file for one run (testing).
* **Values.** Decimals can be written `1.25` or `1,25`. Colors are `RRGGBB` hex. Switches are `0`/`1`.
* **Reading and polling.** The file is read once at start and every module takes its values from that one copy (nothing else
  opens it). `[Ini] PollMs=<milliseconds>` sets how often it is looked at for a save: `0` never (the copy from start-up stands;
  the `wxl reread` command reads it again), `1000` once a second, default `500`.
* **Live reload.** The file is watched (every `[Ini] PollMs`, 500 ms unless set). The log switches, `[Culling]`, `[Animation]`, `[Particles]` and `[Ribbons]`
  (for models loaded afterwards), `[Outline]`, `[SpellArea]` (checked once a second), `[SpellVisualExtra]`, the `[WMO]` idle-buffer settings
  and `[Physics]` (with `WatchIni=1`) pick up a save without restarting. Settings that are only read when something starts (`[Modules]`,
  `[Water] Enabled`, `[EagerPreload]`, `[Memory]`, `[Bones]`, `[Weapons]`, `[Listfile]`, most `[WMO]` shader keys) need a restart.
* **Console.** Open the client console and type `wxl` for the list:

| Command | Effect |
|---|---|
| `wxl list` | the sections of the ini |
| `wxl get <Section> [<Key>]` or `wxl <Section>.<Key>` | every key of a section (`*` marks an overridden one), or one key |
| `wxl set <Section> <Key> <value>` or `wxl <Section>.<Key> <value>` | change it **for this session**; nothing is written to the file |
| `wxl toggle <Section> <Key>` | flip a 0/1 switch |
| `wxl unset <Section> <Key>` / `wxl overrides` / `wxl reset` | drop one override / list them / drop all of them |
| `wxl save` | write the overrides into `WXLSetup.ini` (comments and layout are kept) |
| `wxl path` | which file is in use |

  Example: `wxl set Outline Quest 1` turns the quest outlines on at once; `wxl save` keeps it.
* **Sidecar files** (CSV) live in the `WXL` folder too. The client looks in `WXL\` first, then in the game archives / `DBFilesClient\`
  and beside the executable.

### Modules and logging

Most features are modules: DLLs in `WXL\Modules\` (`wxl_equip`, `wxl_creature`, `wxl_weapon`, `wxl_physics`, `wxl_outline`,
`wxl_modernm2`, `wxl_listfile`, `wxl_spellarea`, `wxl_spellvisualextra`, `wxl_ghost`, `wxl_water`, `wxl_vibrance`) that talk to the client only through the C API in
`Engine/Source/WXL/Sdk/wxl_api.h` (see the README there). They load in file-name order and only in the 64-bit client.

```ini
[Modules]
Enabled=1                  ; 0 = load no module at all
Disable=wxl_physics.dll    ; skip these files (';' or ',' separated)

[Log]
Enabled=0                  ; 1 = write WXL.log (also env WXL_LOG=1 / 0 for one run; the environment wins)
Equip=1                    ; with Enabled=1: set one of these to 0 to silence that module's lines
Weapon=1
Creature=1
Physics=1
ModernM2=1
```

Logging is opt-in and `WXL.log` is not even created while it is off. Lines are tagged by category (`MODULE`, `PHYS`, `M2`, `LISTFILE`,
`AOE`, `SVX`, `OUTLINE`, `CULL`, `WATER`, `SIDECAR`, ...). `WowClient` (the build with the crash logger) writes `WowClient_crash.log`; it now also
records a stack when the process leaves through `exit()`/`abort()`/`std::terminate`, `ExitProcess` or `TerminateProcess`, and the WMO
shader-23 module adds its last steps to `WXL.log` when an access violation happens.

### Equipment, weapons and creatures (`wxl_equip`, `wxl_weapon`, `wxl_creature`)

Sidecar-driven (no DBC editing) retexturing and re-modelling of what a unit wears, holds or is, with the native model baked in memory
and served under a virtual path. Item display ids are `ItemDisplayInfo` ids; creature display ids are `CreatureDisplayInfo` ids.

| File (in `WXL\`) | What it does |
|---|---|
| `WXLItemDisplayModels.csv`, `WXLItemDisplayModelMaterials.csv` | extra models and material/texture patches for equipment displays (collection, shoulder, waist, head ...) |
| `WXLHelmOffsets.csv` | position / scale offsets for a model (columns such as `Model`, `RaceSex`, `Mode`, `Kind`, `Scale`) |
| `WXLEquipAnimations.csv` | `ItemDisplayID,Animations`: `1` = keep that display's extra model in sync with the character's animation (opt-in, no row = 0) |
| `WXLWeaponModels.csv`, `WXLWeaponTextures.csv` | held weapons: `DisplayID, Model1Path, Model2Path, Geoset1, Geoset2` (+ `Model1OffhandPath`, `Model2OffhandPath`, `Geoset1Offhand`, `Geoset2Offhand`, `NoAutoMirror`); textures by `DisplayID, ModelColumn, TextureType, TexturePath` |
| `WXLCreatureModels.csv`, `WXLCreatureTextures.csv` | creatures: `DisplayID, CreatureModelPath, Geoset`; textures `DisplayID, TextureType, TexturePath` (a literal archive path) |

Off-hand weapons without an explicit off-hand model are mirrored at run time on the bone palette (the winding and billboards are
corrected, so a mirrored sword is not inside-out). Collections and helms use the same bone remap, and the engine's hit tests were fixed for
models whose skin was filtered.

```ini
[EagerPreload]
Creatures=1       ; bake every display of WXLCreatureModels.csv at start-up (0 = only when first seen)
Weapons=1         ; same for WXLWeaponModels.csv

[Memory]
MaxWeaponCacheMB=512     ; budget of the baked-model pool; the least recently served entries are dropped
MaxCreatureCacheMB=0     ; same for the creature pool (<= 0 = uncapped; leave it out to keep the built-in default)

[Bones]
CrcPrimary=0      ; 1 = a bone-name CRC match is final when remapping a collection onto a character

[Equip]
CsvOnly=0         ; 1 = ignore what ItemDisplayInfo.dbc carries for extended equipment (its ModelName / ModelTexture lists and the Icon2 attach points, flags and folder);
                  ;     only WXLItemDisplayModels.csv (and the material sidecar) extends a display. A display with no row there is drawn as the stock client draws it.

[Weapons]
GeometricMirror=0 ; 1 = bake the off-hand mirror into the model instead of mirroring the bone palette
CsvOnly=0         ; 1 = a weapon display with a row in WXLWeaponModels.csv is owned by the sidecar alone: the ItemDisplayInfo record's own ModelTexture is left out of the
                  ;     attach (the CSV's texture rows decide) and DBC-authored virtual model names are not baked on demand. Displays with no row are drawn as stock.
```

### Item and creature physics (`wxl_physics`)

A `.phy2` file beside a model (same folder and name; a baked variant uses the `.phy2` of its original model) gives it dangling parts,
simulated by the Domino engine and written back to the bone palette every frame. Extract them with `Tools/m2_extract_phys.py` or the
external `.phy2` extractor linked above. Full details: `Engine/Source/WXLModules/Physics/README.md`.

```ini
[Physics]
Enabled=0              ; the module is off until this is 1
CarryAnchors=1         ; a model with several anchors and no root body: all anchors carry their followers (fewer stuck items on jumps / stairs)
Unstick=1              ; re-seed an instance whose parts are stuck or flung (4 re-seeds in 5 s: off for it for 10 s)
UnstickReach=300       ; percent of the distance to the nearest anchor a bone may trail before it counts as stuck
TeleportYards=6        ; a placement that moves more than this in one frame is a teleport (re-seed)
WatchIni=0             ; 1 = re-read these keys and PhysicsOverride.csv when saved (parts snap back for a moment)

; global multipliers on what every .phy2 says: 1.0 = as the file has it (clamped to the range shown)
GravityScale=1.0       ; -100..100 (negative: parts rise)
LinearDampingScale=1.0 ; 0..100
AngularDampingScale=1.0
InertiaScale=1.0       ; 0.01..100
MassScale=1.0          ; 0.01..100
FrictionScale=1.0      ; result 0..10
RestitutionScale=1.0   ; result 0..1
SwingLimitScale=1.0    ; result 10..170 degrees
TwistLimitScale=1.0
JointStiffnessScale=1.0  ; (only where the file has a motor torque)
JointDampingScale=1.0
MotorTorqueScale=1.0
FollowScale=1.0        ; result 0..1
Buoyancy=1.0           ; -100..100: the gravity multiplier while the unit is swimming (see below)

[Physics.Underwater]   ; applied on top of the values above, only while the unit swims
Enabled=1
BlendSeconds=0.4       ; 0..10: how long the change takes after entering / leaving the water
SurfaceDepth=0.75      ; depth (in bodies) of a swimmer at the water level: no underwater effect there
FullDepth=1.0          ; from this depth the whole effect applies (the head is under)
LinearDampingScale=6   ; any of the multipliers above except GravityScale and Buoyancy
AngularDampingScale=6
```

* **Underwater gravity is the `Buoyancy`, not a product.** Out of the water `GravityScale` rules; while the unit swims the effective
  gravity multiplier is `Buoyancy` (`0` = parts hang weightless, negative = they float up) and the other `[Physics.Underwater]`
  multipliers stack on the dry values. `GravityScale` inside `[Physics.Underwater]` is not used any more (an old
  `GravityScale=-0.2` there becomes `Buoyancy=-0.2` in `[Physics]`). "Swimming" is the client's own swim state, followed up the attach chain
  (weapon -> character -> mount); the effect grows with the water depth between `SurfaceDepth` and `FullDepth`.
* **Per display: `PhysicsOverride.csv`.** One row per item display or creature display; its 14 parameters (the 13 multipliers + `Buoyancy`)
  *replace* the ini's values for that display. Empty, `NA`, `Default`, `Ini` or `-` keeps the ini value. Template:
  `Engine/Source/WXLModules/Physics/PhysicsOverride.example.csv`.

```csv
Kind,DisplayId,GravityScale,LinearDampingScale,AngularDampingScale,InertiaScale,MassScale,FrictionScale,RestitutionScale,SwingLimitScale,TwistLimitScale,JointStiffnessScale,JointDampingScale,MotorTorqueScale,FollowScale,Buoyancy,Note
Item,12345,-1,NA,NA,NA,NA,NA,NA,NA,NA,NA,NA,NA,NA,NA,upside-down variant of the staff
Creature,6789,Default,Default,Default,Default,0.5,Default,Default,1.5,Default,Default,Default,Default,Default,-0.3,a looser mount that floats up when swimming
```

  `Kind` is `Item` (held items: main hand, off hand, ranged, shield) or `Creature` (a unit's model or its mount). Looked for beside the client,
  in `DBFilesClient\`, then in `Data\` or an archive. Comma or `;` separated, `#`/`//` comments, decimal comma accepted.

### Unit outlines (`wxl_outline`)

Silhouette outline of the mouseover/target unit (reaction colored), of quest objectives and turn-ins, and of what the minimap tracks.
Off by default; the module stays loaded and the keys are re-read when the ini is saved (or changed from the console), so switches and
colors can be tried live. Details: `Engine/Source/WXLModules/Outline/README.md`.

| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | mouseover / target outline, colored by reaction |
| `Quest` | 0 | outline quest objectives (always on, from the quest log) |
| `QuestTurnIn` | 0 | NPCs / objects that wait for a completed quest to be handed in (does not need `Quest`) |
| `Tracked` | 0 | what the minimap tracks; `TrackedObjects`, `TrackedCreatures`, `TrackedNpcs` (each default 1) pick the kinds |
| `TrackedRange` | 80 | yards from you for tracked things, 0 = every visible one |
| `HostileColor`, `NeutralColor`, `FriendlyColor` | `FF0000`, `FFFF00`, `00FF00` | reaction colors |
| `QuestColor`, `QuestTurnInColor` | `00C8FF`, `FFD200` | quest colors |
| `TrackedObjectColor`, `TrackedCreatureColor`, `TrackedNpcColor` | `FFA040`, `FF40FF`, `FFFFFF` | tracked colors |
| `QuestThroughWalls` | 0 | 1 = quest outlines show through walls |
| `TrackedThroughWalls` | = `QuestThroughWalls` | same for tracked things |
| `PlayersThroughWalls` | 0 | 1 = a targeted / hovered player is not hidden by walls either |
| `HideBehindObjects` | 0 | 1 = no outline shows through anything in front of the unit |
| `DepthTolerance` | 1 | scales the depth test margin: raise if outlines go missing with walls on, lower if they show through thin things |
| `TransparentUnits` | 0 | 1 = also outline see-through models (ghosts, spirits); `TransparentAlphaRef` (0.05) leaves out texture alpha below it |
| `ExcludeEffects` | 1 | never outline spell / aura visuals attached to a unit; `ExcludePaths` (default `Spells\`) lists the model path prefixes, `,` or `|` separated |
| `Spread`, `Intensity` | 1.5, 2.0 | halo width and strength |
| `Debug` | 0 | 1 = also draw the raw silhouette mask in the top-left corner |

### Bloom (`wxl_bloom`)

Bright parts of the 3D world (spell effects, lamps, lava, the sky) glow into their surroundings. The interface, chat bubbles and floating
names are not affected. Direct3D 9 / 9Ex only. Off unless `[Bloom] Enabled=1`; every key is re-read when the ini is saved, or set from the
console (`wxl toggle Bloom Enabled`). The client's own "Full-Screen Glow" video option (`ffxGlow`) is a separate effect applied afterwards;
turn it off to tune bloom on its own. Details and troubleshooting: `Engine/Source/WXLModules/Bloom/README.md`.

| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | on / off |
| `Intensity` | 1.5 | strength, 0..10 |
| `Threshold` | 0.75 | brightness from which a pixel glows, 0..1 |
| `UpperThreshold` | 0.85 | white and pale pixels brighter than this glow only as much as this, 0..1; 1 = no limit |
| `SoftKnee` | 0.5 | how gradually the glow sets in around the threshold, 0..1 |
| `Radius` | 0.7 | how far the light spreads, 0..0.95 |
| `Levels` | 6 | blur sizes, 1..8 |
| `Saturation` | 1.0 | colour strength of the glow, 0..3 |
| `Tint` | `FFFFFF` | colour multiplier |
| `BlendMode` | `Screen` | `Screen` or `Add` |
| `Debug` | 0 | 1 = show the glow alone |

### Colour vibrancy and contrast (`wxl_vibrance`)

Adjusts the colours of the 3D world, not the interface. Direct3D 9 / 9Ex only. Off unless `[Vibrance] Enabled=1`; every key is re-read
when the ini is saved, or set from the console (`wxl set Vibrance Vibrance 0.4`).

| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | on / off |
| `Vibrance` | 0.25 | -1..1: strengthens dull colours more than vivid ones, below 0 mutes them |
| `Saturation` | 1.0 | 0..2: scales all colours alike, 0 = black and white |
| `Contrast` | 0.0 | -1..1: deeper shadows and brighter highlights, below 0 flatter; black and white stay put |

### Shadow darkness and saturation

Built into the client (not a module). Changes only surfaces in shadow: the live shadows (as far as Shadow Quality draws them) and the
baked terrain shadows. Direct3D 9 / 9Ex with `ps_3_0` only. Re-read when the ini is saved, or set from the console.

| `[Shadows]` key | Default | Meaning |
|---|---|---|
| `Enabled` | 0 | on / off |
| `Darkness` | 1.0 | 0..3: above 1 darker, below 1 lighter, 0 = no darkening |
| `Saturation` | 1.0 | 0..2: colour strength in shadow, 0 = black and white |

### View distance (`[ViewDistance]`)

Draws terrain, buildings, models and ground clutter farther than the video settings allow. Part of the client itself (no DLL). Off unless
`Enabled=1`; re-read when the ini is saved or set from the console.

| Key | Default | Meaning |
|---|---|---|
| `FarClip` | 0 (game's) | yards, 184..2100 (1583 on 32 bit): terrain, WMOs, large models |
| `ModelDistance` | 1.0 | multiplier 0.5..8 on the M2 doodad fade-out distances |
| `GroundClutterDistance` | 0 (game's) | yards, up to 300 |
| `GroundClutterDensity` | 0 (game's) | 16..256 |
| `ScaleFog` | 1 | push the fog end out with `FarClip` |

Creatures, players and game objects appear when the server sends them, so their range is a server setting.

### Ambient occlusion (`wxl_ssao`)

Soft contact shadows in the opaque world; water, particles, spell effects and the interface are not darkened. Direct3D 9 / 9Ex, shader model 3.
Off unless `[AmbientOcclusion] Enabled=1`. Keys and troubleshooting: `Engine/Source/WXLModules/SSAO/README.md` and the example ini.

### Spell area indicators (`wxl_spellarea`)

Colored, terrain-hugging circles, cones and lines for the area of a spell while it is cast, channeled, or lies on the ground (Blizzard,
Consecration ...), plus optional areas for instant spells, spells triggered by auras or missiles, and a fade-out for them. The patches
added: enemies-only mode, chain-spell jump radius, cone angles and custom cone attributes (cone behind / cone as a line), a jump-distance
table exported from the server, instant spells with a fade, triggered spells, adjustable outline thickness, and correct centers for
destination, triggered and ground-effect-tick areas (a ground effect's many tick casts are drawn as one circle). Full user guide with the
tables of what is drawn where: `Engine/Source/WXLModules/SpellArea/SpellArea.md`.

```ini
[SpellArea]
Enabled=0
Own=1                    ; your spells
Others=0                 ; everyone else's too
EnemiesOnly=0            ; 1 = only what hostile units cast / lay on the ground (ignores Own / Others)
Precast=1                ; spells being cast
Channel=1                ; spells being channeled
Persistent=1             ; areas lying on the ground (dynamic objects)
Cones=1
Lines=1                  ; spells flagged CONE_LINE in the custom attributes
LineWidth=4              ; 0.5..40 yards
Chain=1                  ; first-jump circle of chain spells
ChainRadius=12.5         ; 1..60, for chain spells the jump file does not list
Instant=0                ; spells with no cast time show an area where they hit, fading away
Triggered=0              ; areas of spells that an aura, a missile or a cast triggers
InstantFadeSeconds=1.5   ; 0.05..30
Opacity=0.65             ; 0.05..1
MaxOpacity=1.0
OutlineThickness=0       ; yards, 0.05..5; 0 = a twentieth of the radius
HeightRange=0            ; 0..100 yards above/below the center the ground still takes the area; 0 = automatic. Raise for WMO floors
ConeAngle=90
MinRadius=1.0
MaxRadius=60
MaxAreas=16
HarmfulColor=FF3C28
HelpfulColor=3CFF5A
NeutralColor=FFC83C
JumpDistanceFile=SpellsJumpDistance.csv   ; the server's spell_jump_distance table exported to CSV
ConeFile=SpellsCone.csv                   ; spell id, cone degrees (no header)
CustomAttributeFile=SpellsCustomAttribute.csv  ; spell id, attribute mask: 2 = cone behind, 4 = cone as a line
OverrideFile=SpellAreaOverride.csv        ; per-spell shape: SpellId,Shape,Anchor,Radius,Param,Intent
```

A bare file name is looked for in `WXL\` first, then beside the executable; a name with a folder is relative to the client folder.
Examples of every file are in `Engine/Source/WXLModules/SpellArea/*.example.csv`.

The area is painted by the client's projected-texture pass, which has two settings of its own:

```ini
[Decals]
WmoCollisionFaces=1        ; 1 = WMO faces flagged as collision geometry count for ground decals too (custom / converted WMO floors)
ProjectedTextureBorder=1   ; 1 = outside its rectangle a projected texture is transparent instead of smearing its edge texels (alpha and additive blends only)
```

### Extra spell visuals (`wxl_spellvisualextra`)

Kits on the targets while the caster precasts, when the spell goes off, while it channels, a ground kit during the precast and an
optional second projectile (with its own impact, precast and cast kits), from `WXL\SpellVisualExtra.csv`. Keys `[SpellVisualExtra]`: `Enabled` (1), `File`, `Own`/`Others` (1/1),
`Precast`/`Cast`/`Channel`/`Area` (1), `Projectiles` (1), `BirthAnimation` (1), `DecayOnClear` (1), `PollMs` (33), `MaxEffects`/`MaxTargets`
(64/16), `Debug` (0), `Effects` (1) and `EffectsFile` for the ghost effects, `ReloadOnLoad` (1: both CSVs are read again after every loading screen). See the section "Spell visual extras" below and `Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md`.

### Ghost effects (`wxl_ghost`)

Draws the units that have a ghost effect (`WXL\VisualEffectsExtra.csv`, put on units by the eight `...Effect` columns of `SpellVisualExtra.csv`) as translucent
shells tinted in one color, with an unlit sheen (a Fresnel) on their edges, more transparent toward the bottom. Each effect of the CSV chooses, among other things,
whether it **replaces** the unit's model or is blended **over** it, and the color of the tint and of the sheen. The columns are listed in
`Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md`; the ones that shape the look are:

| Column | Meaning |
|---|---|
| `StateTransparency`, `AlphaRampUp` | opacity once ramped up (percent), and the part of the model's height, from the bottom, over which it rises from 0 |
| `Color`, `ColorLevel`, `ColorSlot` | a `ParticleColor.dbc` id, and which of its colors: the tint of the grayscale model (and of the sheen, unless the next ones say otherwise) |
| `FresnelColor`, `FresnelColorLevel`, `FresnelColorSlot` | the sheen's own color, the same way. Empty or 0 = the tint half way to white |
| `EffectType`, `FresnelPower`, `FresnelIntensity` | 1 adds the sheen; how tight it hugs the edges; how bright it is |
| `FadeMs`, `DurationMs` | fade in and out; how long a cast effect lasts |
| `KeepModel` | `0` the effect replaces the model (what is faded is see-through); `1` the model stays and the effect is blended over it; `3` as 1, and the model underneath takes the same alpha and ramp, eased in as the effect starts and back to normal as it ends (the module draws that model itself, unlit). Empty = `[Ghost] KeepModel` |
| `ApplicationPoint` | the last column of the effect (it was `MountOnly`, which is still read): a bitmask of where on the unit the effect is. `0`/empty: the whole unit, as usual (mount, rider, gear and everything attached). Otherwise only the parts whose bits are set, added together: `1` the mount, `2` the body and its armor models (belt buckle, collections, helms, shoulders), `4` main-hand and two-handed weapons, `8` off-hand weapon, `16` ranged weapon, `32` shield, `64` quiver or ammo, `2147483648` (bit 31, the last) every other model of the unit's tree (a pet's, an unknown attachment's). A shield used to be part of `8`: `40` is both. `20` is main hand + ranged weapon, `18` body + armor + ranged weapon, `1` the mount alone (what `MountOnly` 1 was). On the parts it names the effect comes ahead of the unit's other effects there; the other parts keep theirs; nothing shows while none of its parts is there (the mount of a unit that is not mounted) |
| `OverlayTexture`, `OverlayIntensity`, `OverlayScrollX`, `OverlayScrollY` | a texture that takes the place of the model's own environment maps, how bright, and how fast it moves (texture lengths per second, either sign) |

Keys `[Ghost]`: `Enabled` (1), `KeepModel` (1: the default of an effect that leaves the column empty), `BlendModes` (1: a batch the client blends additively or by alpha is drawn blended the same way, so an additive mesh stays see-through where it is black; 0 = every batch as alpha-blended), `MeshAlpha` (1, needs BlendModes: alpha is judged across all the materials of a mesh, and an opaque material's texture alpha is ignored; 0 = every batch on its own), `DepthPrepass` (1), `AlphaRef` (0.35), `Brightness` (1.0), `FlatCurvature` (0.3: the sheen fades
out on surfaces that curve less than this, 1 / yards, such as flags; 0 = off), `FlatDebug` (0: paints the fade, green = sheen, red = flat, to tune `FlatCurvature`), `FresnelPower` (3.0) and
`FresnelIntensity` (1.5) (the defaults of an effect that leaves them empty), `Debug` (0). It does nothing while no unit has an effect, and it leaves the models to the client
when the client is not drawing them with its vertex shaders. See `Engine/Source/WXLModules/Ghost/README.md`.

### WMO doodad hover name

A debugging aid for finding which model file a piece of a building is made of (a doodad that renders distorted, a wrong texture, a misplaced prop). With the toggle on, resting the cursor on a doodad that belongs to a WMO puts one system message in the chat frame, `[WMO doodad] <model path>`, each time the cursor lands on another doodad.

```ini
[WMO Doodad Hover]
WMODoodadHover=0  ; 1 = name the WMO doodad under the cursor in the chat frame
IntervalMs=100    ; how often the cursor is tested
FullPath=1        ; 1 = the model's path in the archive, 0 = the file name only
ShowWmo=0         ; 1 = add the WMO file and the group number the doodad is in
```

* The doodad is found the way the client finds what a click would hit: the cursor's line is cast through the WMO placements (`CMap::VectorIntersect`, with the flags `CGWorldFrame::HitTest` uses for objects), so a doodad behind a wall or hidden by another is not reported, and doodads that are culled are not tested. Doodads of the terrain, units and game objects are not named. The model is measured by its visible triangles.
* It is read live (`PollMs` applies): switch it with `wxl set "WMO Doodad Hover" WMODoodadHover 1`. While the cursor is over the interface, or while the toggle is off, nothing is tested.
* The query leaves the client's state as it found it (the scene's last hit and the last collision object are put back). Code: `WoW/Source/Ui/WmoDoodadHover.*`, called from `CGWorldFrame::Update`.

### WMO retail interior lighting (`.wlx`)

The 3.3.5a client lights an interior WMO group (MOGP flag `0x2000`) from its baked vertex colours alone, modulated 2x, and ignores the light list. Interiors converted from a modern client have almost black vertex colours (the lighting lives in chunks the 3.3.5a format has no slot for), or the converter's flat brightness floor. With the converter's lighting sidecar option on it writes `<root>.wlx` beside the root WMO (format: `WMO_LIGHTING_SIDECAR.md`); this module reads it and rebuilds the vertex colours of every interior group, once, before the group is first drawn.

```ini
[WMO Retail Interior]
WMORetailInterior=0  ; 1 = look for <root>.wlx beside every root WMO that loads (the spelling WMORetaiInterior also works)
AmbientScale=1.0     ; multiplies the ambient term
LightScale=1.0       ; multiplies the sum of the local lights (0 = none)
MocvScale=1.0        ; weight of the source vertex colours (0 = ignore them)
MaxBright=1.5        ; per channel cap on the lit result (1.0 = the texture's own colour, 2.0 = the client's limit)
Wrap=0.25            ; Lambert wrap: 0 = hard terminator, 1 = flat
SpotAsPoint=1        ; MNLD spot lights are lit as point lights (the cone is not decoded); 0 skips them
DoodadSets=0         ; doodad sets whose MNLD lights are baked (comma separated)
Doodads=1            ; 1 = the WMO's doodads in baked groups are lit by the same lights (0 = their stock MODD colour)
Log=0                ; 1 = one line per sidecar and per baked group (category RETAILINT)
```

* **Model:** `colour(v) = ambient(normal) * AmbientScale + MocvScale * 2 * sourceMOCV(v) + LightScale * sum(lights)`. The ambient is the group's `MDAL` colour when it has one, else the root's `MAVG` volume (three colours blended by the vertex normal: colour 1 straight up, colour 2 sideways, colour 3 straight down), else `MOHD`'s ambient. The source MOCV is the un-fixed copy in the sidecar (the converted file's own MOCV has been boosted by the converter). The lights are the root's `MNLD` list: linear falloff between `attenStart` and `attenEnd`, Lambert on the vertex normal with a wrap. No shadows: a light reaches every vertex in range, through walls too, as the radii are authored for rooms.
* **What is written:** the client's own vertex colour array (`CMapObjGroup::m_colorVertexList`, stored colour * 2 = what is shown), alpha untouched so the transition batches keep their blend weights, before the client's portal fade (`AttenTransVerts`) runs. The stock draw and shader 23 both read it. Exterior groups (flag `0x8`) keep the stock world lighting, and so does any group the sidecar has nothing for (no ambient volume, no `MDAL`, no lights) or whose vertex count does not match.
* **Doodads (`Doodads=1`):** the stock client does not light a WMO's own doodads (the M2 models of `MODD`) from the vertex colours: each gets its ambient and diffuse colour from its `MODD` colour when it is created (`CMap::CreateDoodadDef`), which after the conversion no longer matches the room. For a doodad in an interior group the sidecar describes, `CMapObj::CreateRefs` now asks this module for the colour at the doodad's position: the group's ambient (all three `MAVG` colours, the sideways one counted twice) plus every `MNLD` light in range, weighted by falloff squared so the nearest lamp dominates, scaled by the brightest channel when the sum passes 1 (a sum of many lamps clamped per channel would turn white; this keeps the hue). That colour goes through the client's own `AdjustLightmap` with the limits `CreateDoodadDef` uses (diffuse at least 112 bright, ambient at most 96), so the brightness range of doodads is unchanged and only the colour follows the lights: a doodad under a blue lamp is lit blue, one by a warm lamp orange. Doodads made before the sidecar arrived are done when it does (every placement of the WMO in the placement table). Exterior groups and groups without sidecar data keep their `MODD` colour. The model's lighting direction is still the client's fixed interior sun direction: the lights give the colour, not a direction.
* **Async:** the sidecar is read through the engine's async file queue like the `.s23`; a group drawn before it arrives is baked when it is there (its vertex buffers are refilled and shader 23's cached colours dropped).
* **Limits:** the colours are shared by every placement of a WMO, so the doodad set list is global (`DoodadSets`), not per placement. The three `MAVG` colour roles, the `MNLD` field layout and the doodad-set field (offset `0x0C`) are read from one sample WMO and flagged `[HYP]` in the documentation: tune with the scales above. Day / night, material emissive (`F_SIDN`) and per-group fog are not done. The bake runs on the main thread when a group is first drawn (a few ms for a group of 13000 vertices and 33 lights).
* Parser and bake: `WoW/Source/WorldClient/WmoRetailInterior.*`.

### Terrain sidecar (`.adx`): texture layers beyond the 4 of a 3.3.5a ADT

The WarcraftXL converter keeps at most 4 layers per terrain chunk in the converted ADT. With its "Extract sidecar" option on it writes `<tile>.adx` beside `<tile>.adt`; this module reads that file and draws the layers the ADT could not carry (the sample map has up to 8 per chunk, 1283 chunks over 4).

```ini
[TerrainSidecar]
Enabled=0            ; 1 = look for <tile>.adx next to every loaded tile
MaxExtraLayers=12    ; 1..12 extra layers per chunk (3 per blend texture)
DebugMissingTextures=0 ; 1 = log what stops a layer from being drawn (see below)
```

* After the engine draws a chunk, each extra layer is drawn as one more alpha pass over it, exactly like the engine's own layers 1-3 (same vertex buffers, vertex/pixel shaders, lighting, `MCLY` flags 0x80 / 0x40), with the unreduced 8 bit alpha and the chunk's real shadow channel. Chunks with extras are not merged with neighbours.
* The `.adx` is read through the engine's async file queue, never on the render path: a tile is drawn as stock until its file arrives, and the extra layers appear then. A read still pending when the tile is purged is cancelled. While a tile's file is pending its chunks are not merged into shared render chunks, so tiles that have a sidecar keep that minor batching optimisation off.
* `DebugMissingTextures=1` logs once per tile and texture (category `TERRAIN`, tag `[debug]`): a texture id the ADT's `MTEX` does not have, a texture the sidecar cannot name (FileDataID not in the listfile), an `MTEX` name that differs from the sidecar's, a texture file that is in no archive or data folder, a layer without a usable alpha map, and unresolved height textures. It also checks **every** texture in the tile's `MTEX` (not only the extra layers) against the archives and data folders when the tile arrives, ending with a `N of M MTEX textures are missing` line, reports textures that exist but are still not loaded 5 s after first use (heuristic, scanned every 2 s for visible tiles), and writes a per-tile summary on unload (chunks examined, chunks with extra layers, chunks where the extra pass actually ran). Green placeholders on layers 0-3 are therefore covered too. Three seconds after a tile is first drawn it also writes a **full listing of the tile's ground textures**, one line each: file found or not, BLP header (format, size, mips, truncation / unknown encoding flagged with `**`), the mean colour of the texture file itself (DXT only, from the smallest mip), how many ADT layers and sidecar-only layers use it, and the engine's state (loaded / NOT LOADED / no texture object), followed by a totals line. Every 5 s it also logs the terrain's lighting (map ambient / diffuse / specular, the sun constants the terrain vertex shader receives, fog colour) and flags a light that is almost a single colour (`** STRONGLY TINTED`), which colours every ground texture the same way regardless of its content.
* **`AdditiveBlend=1` (default): chunk-sized steps in the ground.** The retail alpha maps are additive weights (the base layer weighs 1 minus the sum of the others; on the sample the sum never exceeds 1). The 3.3.5 shaders blend as a lerp chain, which gives another colour for the same numbers as soon as two non-base layers overlap, and a different one in two neighbouring chunks that list their layers in another order: a visible step along the chunk border (measured on the sample: border mismatch 0.24 with the stock chain against 0.05 for additive, where the texel-to-texel baseline is 0.08). For every chunk with 3 or more sidecar layers the module converts the weights to the exact equivalent chain, `alpha'_i = w_i / (w_0 + ... + w_i)`, at 8 bit, gives the engine that as its blend texture for its own draw (swapped in around the stock draw, then restored) and blends layers beyond the ADT's with the same alphas. Such chunks are not merged with neighbours. `AdditiveBlend=0` restores the previous behaviour (raw alphas, extra layers only).
* **`SpecularNameFix=1` (default): ground that renders as one flat green.** With specular terrain on, the stock client does not load the `MTEX` name as given: it swaps `.blp` for `_s.blp`. Retroported ADTs already list the `_s.blp` files, so the client asked for `..._s_s.blp`, which does not exist, and drew its placeholder for every ground texture. With the fix a name that already ends in `_s.blp` (or has no `_s` variant on disk) is loaded as given. The debug listing shows the name the stock client requests and whether it exists.
* **`WMOScale=1` (default): WMOs placed with a scale.** The MODF entry of a WMO placement has a scale (`SMMapObjDef::m_scale`, 1024 = 1.0; the 3.3.5 format has 0 there, read as 1.0), which the stock client never read (only the doodads' `MDDF` scale was applied): in the sample tiles 184 of 349 placements carry one (0.44 to 1.68). `CMap::CreateMapObjDef` now puts it into the placement matrix (`TerrainSidecar::WmoScale`), for the ADT placements, the low detail ones and the WDT's global WMO. What follows from the matrix: the model; the collision facets (`GetTrisFromQuery` hands the group's triangles to the world through that matrix and the normals are normalised there; the segment tests run in the WMO's local space and report a parameter along the segment, so they are scale independent); the culling box (rebuilt from the model bounds through the matrix); the doodads placed inside the WMO. The bounding sphere radii (the placement's and each group's) were the model's own and are now multiplied by the matrix's scale (`PrepareMapObjDef`, `CreateMapObjDefGroups`, `CMapObjDef::UpdateMoved`), and a scaled placement turns `GxRs_NormalizeNormals` on for the stock fixed-function lighting. Light radii of the WMO's own lights are not scaled. `WMOScale=0` ignores the field as before.
* `DebugTintExtra=1` draws every extra layer as a flat colour (layer 4 red, 5 blue, 6 yellow, 7 magenta, 8+ cyan) instead of its texture. Ground that keeps its look (or stays green) with it on is drawn by the engine's own layers 0-3; ground that turns into those colours is the extra pass.
* The sidecar is checked against the ADT (same texture ids for the first layers); a mismatch ignores that chunk and logs it (category `TERRAIN`).
* **Not done:** layers 0-3 keep the 4 bit precision of the converted ADT; height textures / MTXP height blending and the MTXP UV scale are parsed but not applied; the fixed function and big alpha (`MPHD` 0x4) terrain paths are left alone; `.mpx` is not used.
* Parser: `WoW/Source/WorldClient/AdxFile.*` (no engine dependencies). Test it with `Tools/WxlModuleTest/run_adx_tests.sh <folder with .adt/.adx>`.

### Modern water (`wxl_water`)

Lakes, rivers, the sea and indoor pools shaded with moving waves, refraction, foam, sun highlights and scene reflections (magma and slime
keep the client's look). Off by default: the DLL refuses to load unless the main ini says

```ini
[Water]
Enabled=1
```

Its own settings are in **`WXL\Modules\wxl_water\wxl-modern-water.ini`**, next to the required `waterdata.bin` (binary, not part of the
patches: copy it from the standalone `wxl-modern-water` module into `Engine/Source/WXLModules/Water/data/` before building). They are
re-read within a second while the game runs. The log is `WXL\Modules\wxl_water\wxl-modern-water.log`.

| Key | Default | Meaning |
|---|---|---|
| `Water` | 1 | 1 = modern water, 0 = the client's own |
| `WaterQuality` | 2 | 1 = 128 waves, sky reflections; 2 = 128 waves, scene reflections; 3 = 256 waves, finer reflections |
| `WaterWaves` | 0.7 | wave height 0..2 (0 = flat) |
| `WaterWind` | 3.0 | 0.5..10, stronger = longer, rougher waves |
| `WaterFoam` | 1.0 | 0..2 |
| `WaterReflections` | 0.75 | 0..2 |
| `WaterReflectionRange` | 0 | yards from the camera past which the scene stops reflecting (sky only); 0 = no limit, try 30..60 |
| `WaterSpecular` | 1.0 | sun / moon highlight, 0..4 |
| `WaterClarity` | 0.7 | 0.25..4, larger is clearer |
| `WaterZoneColors` | 0.7 | 0..1, how much the zone's own water colors tint the water |
| `WaterRipples` | 0.5 | 0..2 ripples and wakes of units (reach about 24 yd around you, 32 nearest units) |
| `WaterClientSplashes` | 0 | 0 = hide the client's flat splash discs and V wakes while modern ripples run, 1 = keep them |
| `Multisampling` | 1 | keep the game's multisampling when the driver can copy the multisampled depth (NVAPI / RESZ) |
| `WaterDebugView` | 0 | 1 normals, 2 foam, 3 transmittance, 4 reflection, 5 liquid class, 6 ripples, 7 / 8 scene depth before / after the water |
| `LogLevel` | 1 | 0 errors, 1 info, 2 debug |

`Enable`, `EngineHooks`, `Overlay` and `OverlayKey` belong to the standalone module and do nothing here. While modern water draws, the
client's water surfaces write depth whatever the liquid depth setting says (the water reads its surface back from the depth buffer).

### Multi-textured particles and ribbons

```ini
[Particles]
MultiTextureCsv=0          ; 1 = look for <model>.csv beside each model: emitters marked Multitextured=Yes draw all their textures (up to three)
MultiTextureBlend=Multiply ; Multiply = one pass, layers multiplied; Add = one additive pass per texture
MultiTextureGain=2         ; Multiply only: 1, 2 or 4, how far the product's colour is doubled (2 makes a 50% grey layer neutral)

[Ribbons]
MultiTextureBlend=         ; empty / Off (default) = as the model says; Multiply or Add forces it for every ribbon with 2+ textures
MultiTextureGain=2

; optional motion of the 2nd, 3rd and 4th texture of an emitter (same keys in both sections; first texture never moves)
Texture2XTranslation=0.00  ; texture lengths per second, + = left to right (may be negative)
Texture2YTranslation=0.00  ; + = top to bottom
Texture2Rotation=0.00      ; whole turns per second about the texture's centre, + = clockwise
; Texture3... and Texture4... the same
```

The particle CSV columns are `Emitter ID, Particle texture ID, Texture path, Multitextured, Blending` (`Blending` 4 = additive); the extractor
that makes them is in `Tools/`. A model that comes from a virtual path (weapon / creature override) uses the CSV of its original model.
Ribbon multi-texture data is already inside retro-ported modern `.m2` files. Changes apply on the next frame for the motion keys and for
models loaded afterwards for the blend keys.

### World, WMO and culling

```ini
[WMO]
Shader23=1                 ; 1 = WMO materials of "shader 23" (listed in a <root>.s23 sidecar beside the root WMO: up to four blended layers, UV sets and weights) draw as a layer blend
Shader23SinglePass=1       ; 1 = one draw per batch (pixel shader blends the layers) instead of one per layer
Shader23SinglePassGuard=1  ; 1 = an exception inside the single pass is logged and falls back to the per-layer draw instead of crashing
Shader23GpuLighting=1      ; 1 = the outdoor sun lighting of the single pass is done by the device (fixed-function light 0, as the stock path with shaders off); 0 = on the CPU (NumWMOSpecialS23 slots)
Shader23Debug=0            ; 1 = also log buffer creation and the first draws
NumWMOSpecialS23=2         ; 1..256 placement orientations of one group lit with the persistent outdoor-lighting path
Shader23IdleMs=20000       ; a group's GPU buffers not drawn for this long are freed (0 = never; 1000..3600000)
Shader23SweepMs=2000       ; how often that idle check runs (100..600000)
GroupClusters=1            ; 1 = "<root>_csN" groups (split off by converters) are drawn and portal-culled together with their root group

[World]
DoodadListEarlyOut=0       ; 1 = stock behaviour: stop walking a chunk's size-sorted doodad list at the first one too small
```

**Device sun lighting of the single pass** (`Shader23GpuLighting=1`): the outdoor groups of the single pass used to be lit on the CPU (`LitSlot`: per placement orientation `saturate(baked + 0x7F/255 * (ambient + sunDiffuse * max(0, N.L)))`, refilled when the sun moved,
within a per-frame vertex budget) because the per-layer path keeps the layer weight in the vertex alpha, which device lighting would overwrite. The single pass has the weights in texture coordinates 4 and 5 and an alpha of 1, so
`DrawSinglePass(gpuLit)` now binds a static position+normal buffer (`PosNormalBuffer`, the stock PN layout, so still three streams) and the static baked colours (`BaseColorBuffer`), and `ApplyDeviceSun` sets what the stock fixed-function
`SetLighting` mode 1 sets: `GxRs_ColorMaterial` 2 (vertex colour = emissive), material diffuse `0xFF7F7F7F`, light 0 = the day/night sun with `m_light1` ambient and diffuse. The device computes the same formula per vertex, with the group's world matrix
applied to the normals (`GxRs_NormalizeNormals` on, a placement can be scaled). The pixel shader and the fixed-function fog are unchanged. `CMapObj::s_lightingMode` is reset so the stock path sets its own light afterwards. If the batch cannot be drawn this way
(no normals, no device buffer, an exception) the CPU lit path runs as before; the per-layer path is still CPU lit.


**Sampling profiler** (`[Profiler] Enabled=1`, off by default): a helper thread suspends the main (render) thread for a few microseconds `IntervalMs` (default 2) apart, walks its stack and every `ReportSeconds` (default 10) writes a report to `WXL.log`, category `PROFILER`: the share of own time by module (client / d3d9 and the GPU driver / ntdll waits), then the `TopCount` (25) hottest functions by own time (`self`) and including their callees (`incl`), each as `module+0xOffset` of the function start. The client has no symbols; resolve the offsets against the exe (its `.pdata` gives the function bounds). `StackDepth` (32) is how many frames are walked per sample. Costs about 1% of the main thread; x64 MSVC builds only.

The WMO patches also draw blended batches after the opaque ones (without writing depth), honour a material's own blend mode inside the
transparency range of the batch list, and no longer hide later doodads of a chunk while an earlier doodad's model is still streaming in.

`[Culling]` switches turn off the ways a WMO can hide other objects. Every key defaults to 0 (stock behaviour), they are re-read when the
ini is saved:

| Key | Effect when 1 |
|---|---|
| `DisableWmoCulling` | master switch: nothing that belongs to a WMO may hide other objects (covers `DisableViewerWmoCull`, `DisableWmoOccluders`, `DisableOcclusionVolumes` and `DisableHorizonBuffer`) |
| `DisableViewerWmoCull` | being "inside" a WMO no longer hides the exterior (terrain, outdoor WMOs, liquid, M2) |
| `DisableWmoOccluders` | WMO groups stop hiding what is behind them (horizon buffer occluders) |
| `DisableOcclusionVolumes` | the hardcoded occlusion volumes (e.g. the Stormwind wall quad) are not built |
| `DisableHorizonBuffer` | nothing is hidden behind terrain or occluders (like the `showCull` command, from start-up) |
| `DisableWmoFrustumCull`, `DisableSceneBoxCull` | bisecting tools: exterior groups are never rejected by the frustum / scene box (not covered by the master switch) |
| `DisablePortalCulling` | every group is culled only by its own bounds, portals or not (costs draw calls; not covered by the master switch) |
| `TraceWmo=<text>` | with `[Log] Enabled=1`: log why a WMO whose path contains `<text>` is not drawn (`*` = all, very chatty) |

### View distance and fog

The client registers the CVars `farclip` (view distance, no longer capped at about 1580 yards), `horizonFarclipScale` (how far the low
detail horizon terrain reaches, as a multiple of `farclip`) and `fogDistanceScale` (default 1: fog ends at the view distance; below 1 pulls it
in, above 1 up to 12 pushes it past the edge, 0 turns distance fog off). The addon in `Addons/WowDecompViewDistance` (copy it to
`Interface\AddOns`) adds an Interface Options panel "View Distance & Fog" with a slider for each and a `/viewdist <yards>` command.
These are CVars (`SetCVar` / `Config.wtf`), not `WXLSetup.ini` keys.

### Animation

```ini
[Animation]
ScalePrecastToCastTime=0   ; 1 = the animations of the spell precast kits' effect models (the visual effects on the caster while it casts, and the module's target and ground precast kits) play at sequenceDuration / castTime, so they end with the cast bar (haste included; channels and instants never scaled; the caster's own character animations are not touched)
PrecastMinSpeed=0.5        ; limits of that playback speed (1.0 = authored speed)
PrecastMaxSpeed=2.0
LoopShorterAnimations=0    ; 1 = an effect sequence naturally shorter than the cast keeps its authored speed and loops; longer ones are still fitted
Debug=0                    ; 1 = log to WXL.log (category ANIM) every precast kit effect sequence: kit, sequence, length, cast time with haste, cast speed modifier, limits, the speed chosen and why (or why it was not scaled)
```

Flying mounts and units in flight pick the first flight animation their model has (`MOUNT_FLIGHT_*` 548/556/552/554/562, then the
`ANIM_FLY_SWIM_*` twins, then the swim set); there is no key for it. The extended animation id table and the behaviour aliases that
make modern animation ids resolve are in `Tools/AnimIds/`.

### Listfile and modern M2 (`wxl_listfile`, `wxl_modernm2`)

`wxl_modernm2.dll` lets the client load models from later builds (`MD21`, inner versions 272-274) and `wxl_listfile.dll` turns a file id
into a path using `WXL\listfile.csv` (`<id>;<path>` per line), so a modern model's `TXID` textures get their real names. A file that is not in
the listfile is answered with a "not found" name that the client cannot open, so it shows its own green texture / checkered cube. The
modern M2 module has no keys of its own (log switch `[Log] ModernM2`); without it a modern model is refused and stock models load as before.

```ini
[Listfile]
Eager=1                    ; 1 = read the whole listfile into memory at load; 0 = stream it at run time and cache the answers
Path=WXL\listfile.csv      ; relative to the client folder, or absolute
CheckExists=1              ; 1 = also ask the client whether the file the listfile names is really there
NotFoundName=WXL\NotFound  ; the name handed out for a missing file (.blp / .m2 is added by kind); pick one that exists in no archive
```

Details: `Engine/Source/WXLModules/ModernM2/README.md` and `Engine/Source/WXLModules/Listfile/README.md`.

### Textures, archives and engine fixes (no keys)

* **PNG textures.** A texture that asks for `X.blp` and finds none uses `X.png` of the same name (loose or in an archive; every PNG color type, bit depth
  and interlacing is read, mip chain when both sides are powers of two) before giving a green texture.
* **DXT equipment skins and baked NPC textures.** Character components can be DXT1/3/5 BLPs, and NPCs that use a character model without a
  baked NPC texture in `CreatureDisplayInfoExtra` get one composed automatically.
* **Patch MPQ names.** Patch archives may be named `patch-<token>.MPQ` or `patch-<locale>-<token>.MPQ` where `<token>` is 1 to 3 digits or 1 to
  3 letters. Load order, lowest to highest priority: numbers ascending, then letters alphabetically (`a`, `aa`, `aab` ... `ab` ... `b` ... `zzz`).
* **64-bit crash fixes.** Native `.m2` materials whose base-layer index goes negative, and hit-test triangles that leave their section, no
  longer index memory far outside their arrays.
* **Device-state rule for modules** (developer note, `Engine/Source/WXL/Sdk/wxl_d3d9_guard.hpp`): a module that draws on the client's Direct3D 9 device
  must save the whole state first and change nothing if any read fails, because the device is shared with the client and the client's state
  cache would otherwise keep the leftovers. The outline and water modules follow it.

## Ghost effects: implementation

**The library and the moments** (`wxl_spellvisualextra`, `VisualEffectsExtraCsv.h`, `SpellVisualExtra.cpp`). `VisualEffectsExtra.csv` is parsed by `ParseEffects` into an
`EffectTable` (an effect per id: opacity, ramp, `ParticleColor` id, level and slot, type, Fresnel power and intensity and color, fade, duration, keep-model), and handed to the core by
`ghostSetEffects` as `WxlGhostEffect`s with the color already read from `ParticleColor.dbc` (`ghostParticleColor`, a `CImVector`: `0xAARRGGBB`) and the ini defaults filled in.
The eight `...Effect` columns of `SpellVisualExtra.csv` are `Row::fx[8]` (`kFxCasterPrecast` .. `kFxTargetState`), and a row with only effects is kept. The module puts
an effect on a unit with `ghostApply(unit, token, effect, duration)` and ends it with `ghostRelease(unit, token)`; the token is the module's own id of that moment, so
it ends exactly what it started. Precast: with the cast's targets, in `StartCastKits` (once per cast, `CastState::fxDone`), released with the cast's kits. Cast:
`HandleGo`, with the effect's duration and no tracking. Channel: `HandleChannel`, re-evaluated when the channel's target changes. State: `PollState` asks
`ghostAuraHolders` (every aura of every visible unit, four times a second), looks each spell up like any other (`RowFor`) and keeps one entry per (unit, spell, caster or
target) that it releases when the aura has not been seen for a poll.

**Reload after a loading screen** (`SpellVisualExtra.cpp`, `OnTick`). `SpellVisualsClear` (the world being torn down, which a loading screen starts with) calls `spellvisualhost::Reset`,
which calls the module's ticker with `reset = 1`; the module forgets what it was drawing (`ForgetAll`) and, with `[SpellVisualExtra] ReloadOnLoad=1` (the default), sets `g_reloadAfterLoad`. The ticker
(`SpellVisualsTick`) is called every frame of a world, so the first ordinary tick after the reset is the first frame after the loading screen: there `ReloadSidecars` reads `SpellVisualExtra.csv` and
`VisualEffectsExtra.csv` again (`LoadSidecar`, which also hands the second projectile table to the core, and `LoadEffects`, which hands over the effect library) whatever the files' time stamps say. The once-a-second
stamp check is unchanged and still picks up a file saved while playing. Nothing is read before the first look at the files (`g_loaded`), so a reset during start-up does not read twice. `OnWorldEnter` is declared
in `Event.h` but nothing in the client raises it yet, which is why the reset signal is used.

**The state** (`Engine/Source/WXLApi/GhostTable.h`, `GhostHost.cpp`). `GhostTable` is engine-free (tested by `Tools/WxlModuleTest/run_ghost_tests.sh`): the library, and per
unit a list of entries `{token, effect, start, end, released}`. `Resolve(now)` drops the finished ones (an entry is finished when its end or release is older than its
effect's fade) and answers, per unit, the entry that started last with its fade (in over `fadeMs` from the start, out over `fadeMs` from the end or release), so the effect
before it comes back when it ends. `GhostHost.cpp` adds the engine: `States` turns each unit guid into the **root of its model tree** (`CGUnit_C::GetObjectModel`, followed
through `CM2Model::m_attachParent`: a mounted unit's root is its mount, so mount, rider and gear share it) with the fade folded into the alpha, `AuraHolders` walks
`ClntObjMgrEnumVisibleObjects`, `ModelBoundsZ` (`ModelAccess.cpp`) reads the model's bounding box with the same guards as the other model reads, and `Reset` (from
`SpellVisualsReset`, with the spell visuals' own) ends everything when the world is left.

**Shifting colors** (`GhostColor.h`, `GhostHost.cpp`). `ColorLevel` / `FresnelColorLevel` -1 in `VisualEffectsExtra.csv` makes the module send the core all three levels of the `ParticleColor.dbc`
row (`WxlGhostEffect::colorCycleArgb[3]`, `fresnelColorCycleArgb[3]`, with `colorShiftMs` / `fresnelColorShiftMs` = the `ColorShiftTime` / `FresnelColorShiftTime`; a missing level takes the start
color). `GhostTable::Resolve` now reports each layer's age (ms since its entry began), and `GhostHost.cpp`'s `States` works the current color out from it each frame with `ShiftedColor`:
the position on the round is `age mod period` scaled to three legs, level `leg` to level `leg + 1` (the last back to 0), each channel (and the alpha) mixed linearly and rounded. The renderer is
not told: it still gets one `colorArgb` and `fresnelColorArgb` in each `WxlGhostState`, which now change from frame to frame. The ParticleColor lookup happens once, when the library is handed over.

**The draw** (`wxl_ghost`, `Engine/Source/WXLModules/Ghost/Ghost.cpp`). The device's indexed `Draw` (`CGxDeviceD3d`, `CGxDeviceD3d9Ex`) raises the new **`OnM2BatchDrawPre`**
(`M2BatchDrawPreArgs {device, model, skip}`) just before its `DrawIndexedPrimitive`, for the batches the renderer names; a subscriber that sets `*skip` stops the native draw, and
`OnM2BatchDraw` still follows with the same parameters, so the module draws the batch itself with the buffers bound. The renderer names every batch of every pass
(`BlendedM2BatchesWanted`) only while `ghostSetRendererActive(1)` is in force, which the module sets while some unit has an effect. For each batch of a ghost's model (found by
following `modelInfo` parents to the root `ghostStates` names) the module draws one **layer per effect** the unit has (two or more while one effect hands over to another; their
weights, `WxlGhostState::fade`, add up to at most 1 and the alpha already carries them). A layer is:

* a vertex shader built from the **bound vertex declaration** that repeats the client's M2 vertex shader (bone palette from `c31`, three registers a bone; projection in `c2..c5`:
  both from `ShaderEffect.cpp`) and outputs the uv, the sheen's rim (`1 - abs(dot(N, V))`, the viewer being the origin of view space; the absolute value so that the back of a
  two-sided surface is as turned away as its front), the vertex's height in its model (`(z - zMin) / height` from the bounding box, for the ramp), and the view-space normal and position;
* a pixel shader that takes the batch's texture as luminance, tints it, adds the sheen unlit in the sheen color (`FresnelColor`, else the tint half way to white), and ramps the alpha.
  The shader is compiled as `ps_2_a`, whose derivatives measure how much the surface **curves** (the change of the normal per unit of distance across the screen); the sheen is
  scaled by `smoothstep(0, FlatCurvature, curvature)`, so a flat surface (a flag) gets none. Without `ps_2_a` it falls back to `ps_2_0` and the plain sheen, and says so in the log.

**Keeping or replacing the model** is per layer, `WxlGhostState::keepModel`. In `OnM2BatchDrawPre` the client's own draw is stopped when any layer of the unit replaces the model (`0`) or
asks for the model underneath to follow it (`3`); otherwise it runs and the layers are blended over it. A layer that keeps the model draws with no depth write and a small depth
bias toward the viewer (the sign following the client's depth function) so it does not fight the draw under it; a layer that replaces it restores the client's depth state, and the first
of them does the depth-only pass first when `DepthPrepass=1` (only for opaque and alpha-tested batches). For `3` the module draws the model itself first (`kUnderHLSL`: the texture as it is, with the opacity
`1 - sum(weight * (1 - alpha * ramp))` over the unit's mode-3 layers, at most four), so the model eases into the effect's alpha and ramp as it fades in and back as it fades
out, and the overlay is drawn over it as with `1`. That model is unlit (the client's own shaders are not reproduced), and without its shader the batch is left to the client. The
device state is saved and put back with `d3d9guard::ScopedDeviceState`. Whatever fails (no shaders, a shader that does not compile, no state block) leaves the batch to the client: the
draw is only skipped after everything for it exists. `[Ghost] Debug=1` logs the vertex format, the projection and bone constants of the first ghost batch, and the model height it
found; `FlatDebug=1` paints the sheen's fade instead of the effect.

**Blend modes** (`BlendModes=1`): `OnPre` reads the batch's `D3DRS_ALPHABLENDENABLE` / `SRCBLEND` / `DESTBLEND` from the device, where the client has set them for that batch, and
classifies it: destination `ONE` is additive (`Blend::Additive`, with whether the source alpha is used), destination `INVSRCALPHA` is alpha (`Blend::Alpha`), blending off is opaque, anything else (the multiplying
modes) is left to the client. The layers are then drawn with `SRCALPHA` / `ONE` for an additive batch (so a black texel adds nothing: the pixel shader takes the brightest channel as the grayscale, with no 0.3 floor, and
multiplies the sheen by it) or `SRCALPHA` / `INVSRCALPHA` otherwise; the texture's alpha multiplies the opacity for an alpha batch and for an additive one that uses the source alpha (`c15` of the pixel shader, `c17` of the
KeepModel 3 one); the alpha reference is 0 for a blended batch and it writes no depth in the depth-only pass.

**Mesh alpha** (`MeshAlpha=1`): `OnBatch` keys the batches of a frame by (model, triangle range) in `meshes_`. A batch whose client state has no alpha test (`D3DRS_ALPHATESTENABLE`) and no blending
is opaque: its texture alpha is not cut at `AlphaRef` (it was, and left holes where the alpha is a mask). The first opaque batch of a mesh marks it (`opaqueShell`); a later opaque or alpha-blended
batch of it is a second material over the same triangles. For a layer that replaces the model it is drawn with a strict depth test, without depth writes, and then a depth-only pass writes its own
pixels (the same triangles are at the same depth, so only what the first left uncovered is drawn): the union of the coverage, with no stacking. For a layer over the client's draw the alpha-blended
one is drawn with `c15.z = 1`, where the pixel shader raises the opacity to `a * t / (1 - (1 - t) * a)`, which puts the shell back to `a` after the client's draw covered it by `t`.

**Overlay texture** (`OverlayTexture` column, `WxlGhostEffect::overlayTexture`): `ghosthost::States` opens the file once (`TextureCreate` with the flags a model texture gets), makes the client's D3D texture
with `TexMarkForUpdate(.., 1)` when it is first needed, and hands the renderer its `IDirect3DBaseTexture9*` in `WxlGhostState::overlayTexture` each frame (null until it is ready or if the file is missing,
which is logged once). The scroll offsets are worked out from the layer's age (`ScrollOffset`: the speed in texture lengths per second, wrapped to 0..1, so a long-lived effect keeps its precision). In the
module the texture is not laid over the model, it replaces the model's environment maps. `CM2SceneRender::DrawBatch` names the environment-mapped texture units of the batch it draws
(`wxl::events::M2EnvUnits`, read off the batch's shader id the way `CM2Shared::GetEffect` picks the `Env` vertex shaders: bit `0x80` the first unit, bit `0x08` the second, and the fixed combiners
`0x8001..0x8003` their second unit; `ghostBatchEnvUnits` hands the mask to the module, bit 4 says unit 0's texture matrix is stage 1's). On those units: the shell's pixel shader, built a second time with
`GHOST_ENV` (the plain one is untouched; if the second cannot be made the batch is drawn plain), reads the effect's texture at the view-space normal's x and y plus the offsets, as the batch's texture when
unit 0 is the environment map and added to the color when unit 1 is; the model underneath (KeepModel 3) does the same for unit 0; and the client's own draw (KeepModel 1, `TextureMode` 1) has the
texture on that stage, wrapping, and the scroll added to its texture matrix (`c6 + 2 * stage`) for the draw, everything put back in `OnBatch`. As the device may not answer a `Get` (`wxl_d3d9_guard.hpp`),
every read that undoes the swap is checked first and nothing is changed if one fails. A batch with no environment map, and a model without normals, is left as it is. With `TextureMode` 0 (the texture's own alpha multiplies what it adds: `c19.y`) nothing is swapped: the same `GHOST_ENV` shader gets the texture on stage 1 for every
non-additive batch of a model with normals, and adds it to the color (`c18.w = 1`); the layer's alpha carries the fresnel sheen, so the rim brightens it too.

**Effects with no color** (`Color` empty in `VisualEffectsExtra.csv`): `SpellVisualExtra` sets `WxlGhostEffect::keepColors`, the core hands it on in `WxlGhostState::keepColors`, and the pixel shader
takes `c12.w` as 1: the batch's texture goes out as it is (`lerp(grayscale * tint, texture, c12.w)`), with no grayscale and no tint. The opacity (`StateTransparency`), the ramp and the sheen are not changed
(the sheen is white unless `FresnelColor` is set). A `Color` that is set, even if the DBC id is not found, is the grayscale tinted as before.

**Application points** (`ApplicationPoint` column of `VisualEffectsExtra.csv`, `WxlGhostEffect::applicationPoint`, a bitmask of `WXL_GHOST_POINT_*`: 1 mount, 2 body and armor, 4 main hand, 8 off-hand weapon, 16 ranged, 32 shield, 64 quiver, bit 31 everything else; 0 = the whole unit): `GhostTable::Resolve` keeps the effects that have one apart from the effects of the whole unit. While one shows, each part of the unit has its own list of layers: the effects whose point includes the part take their share first (newest first) and the effects of the whole unit get what is left. Parts with the same list share it: a `WxlGhostState` has a `scope` that is a bitmask of the parts it is for (`WXL_GHOST_SCOPE_*`, the point bits plus `OTHER` for the rest of the tree; 0 = all), so with nothing but whole-unit effects there is one layer set with scope 0, as before. `ghosthost::States` knows whether the unit is mounted (its model hangs on another one) and says so in `WxlGhostState::mount`; with no mount the mount bit is dropped from a scope (and a layer that was only for it is dropped). The renderer's `FindStates` works out which part a batch's model is (`Ghost::PartOf`): the root of a mounted unit is the mount, the character's own model is the body, and a model that hangs on the character is told by the attachment point it hangs on (`WxlModelInfo::attachId`: 5, 6, 11, 19 and 53 are armor, so the body; 0 and its sheath 28 the shield; 2 and the off-hand sheaths the off-hand weapon; 3 the ranged weapon and 4 the quiver; 1 and the main-hand sheaths the main hand) unless `OnHandItemAttached` named the inventory slot that sits at that point (15 main hand, 16 off hand, 17 ranged), which is what tells a bow in the left hand from an off-hand weapon. A model that is none of these (a pet's model, say) is `OTHER`, bit 31: only an effect of the whole unit reaches it.
Every other batch rule (blend modes, `KeepModel`) is per layer and unchanged.

**The API's shape.** `WxlGhostEffect` (the library) and `WxlGhostState` (what `ghostStates` answers) grow by fields at the end (`keepModel`, `fresnelColorArgb`, and in the state
`fade`), so the core and the modules that use them are built together.

Limits: the batches of a model draw in the client's order, so one drawn before the one in front of it blends under it (the depth pass only keeps one layer **within** a batch);
a batch with several texture layers is drawn once per layer; batches the client blends by multiplying (shadows, decals) are left to the client; the model's own shadow and the unit
outline are not changed; the curvature test is a screen-space estimate, so a flag that ripples a lot may need a higher `FlatCurvature`. The vertex shader assumes the constant layout above,
read from the source: `Debug=1` is how to confirm it on a given client.

## Spell visual extras (`SpellVisualExtra.csv`): implementation

Adds extra spell visuals on the **targets** of a spell (and a **second projectile**) from a sidecar file, without touching the DBCs. The
client already draws a spell's own kits on its caster and its impact kit on the targets; this adds kits at moments the DBC has no column
for. User-level documentation (columns, behaviour, settings, troubleshooting) is in
`Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md`; this section is about how it is built.

### What it does

`WXL\SpellVisualExtra.csv` has one row per `SpellVisual.dbc` id (the `SpellVisualID` of the spell in `Spell.dbc`; a spell finds its row
through either of its two ids), or, with the last column `SpellID` filled in, one row for that spell alone: `ParseSidecar` puts those in a second table (`g_spellRows`), and `RowFor(spell)`
looks there first and takes that row whole, else goes through the spell's visual ids as before (the second-projectile cells stay in ID rows: the core launches projectiles by visual id).
Every kit column is a `SpellVisualKit.dbc` id, 0 or empty for none. The file is read again whenever it is saved.

| Column | Effect |
|---|---|
| `TargetPrecastKit` | looping kit on the target of the cast while the caster precasts; removed when the cast bar ends |
| `TargetCastKit` | one-shot kit on every unit the spell hit, when it goes off |
| `TargetChannelKit` | looping kit on the target of the channel while the caster channels |
| `TargetPrecastAreaKit` | looping ground kit on the target area during the precast (like the area kit of Blizzard or Consecration), scaled to the spell's radius |
| `SecondProjectile`, `SecondImpactKit`, `SecondPrecastKit`, `SecondCastKit`, `SecondProjectileMotion`, `ProjectileFlags` | a second projectile, its impact kit, and two caster kits that go with it: `SecondPrecastKit` (looping, during the precast) and `SecondCastKit` (once, when the spell goes off), each played **instead of** the visual's own precast / cast kit when the second projectile is queued for that cast, and falling back on the visual's own kit when empty, and `SecondProjectileMotion`, the `SpellMissileMotion.dbc` motion function the second projectile flies with (empty or 0 = the first projectile's); flags `0` both every time, `1` alternate, `2` random |

Looping kits play their model's **birth** animation, then its **hold** (or **stand**) on a loop, and the **decay** when taken off.

### Where the code is

| Part | Files | Role |
|---|---|---|
| Module (`wxl_spellvisualextra.dll`) | `Engine/Source/WXLModules/SpellVisualExtra/` | reads the ini and the sidecar, decides which kit goes where and when. Built against the SDK only (`Engine/Source/WXL/Sdk`) |
| Sidecar parser | `SpellVisualExtraCsv.h` | plain function over text: separators `;` `,` tab, optional header, comments, bad cells and rows named by line |
| Core host | `Engine/Source/WXLApi/SpellVisualHost.cpp/.h` | the module's engine access: spell visual ids, playing and clearing kits with the client's own code, the spells that went off, the second projectile table |
| Client-facing calls | `Engine/Source/WXLApi/SpellVisualRender.h` | what the client calls (`Tick`, `Reset`, `NoteSpellGo`, `PlanProjectiles`) without the module API header |
| Projectile choice | `Engine/Source/WXLApi/SpellVisualProjectiles.h` | which projectile goes this time; plain C++ over plain data |
| Module API | `Engine/Source/WXL/Sdk/wxl_api.h`, `Engine/Source/WXLApi/ApiTable.cpp` | the table members and structs below (`WxlSpellVisualProjectile` now also carries `secondPrecastKit` and `secondCastKit`, before `flags`) |
| Client hooks | `Spell_C.cpp`, `SpellVisuals.cpp`, `Missile_C.cpp/.h`, `Effect_C.cpp/.h`, `Object_C.cpp/.h` | see "Changes in the client" |
| Tests | `Tools/WxlModuleTest/` | `spell_visual_extra_test.cpp` (module through the C ABI against a fake core), `spell_visual_projectile_test.cpp`, `run_spell_visual_extra_tests.sh` |

The module is 64-bit only. A 32-bit build compiles the host as no-ops (`WXL_ALLOW_32BIT_HEADER`).

### The module API it adds

Appended to `WxlApi` (grow-only; a module checks `WXL_API_HAS(api, member)`). The module also reads what the spell area module reads
(`spellAreaCasters`, `spellAreaPendingCast`, `spellAreaEffects`, `spellAreaObjectPose`).

| Member | Purpose |
|---|---|
| `spellVisualIds` | the two `SpellVisualID` of a spell |
| `spellVisualKitExists` | whether `SpellVisualKit.dbc` has a row |
| `spellVisualPlayKit` | plays a kit on an object or at a ground point (`WxlSpellVisualPlay`: kit type, radius, flags such as `WXL_SPELLVISUAL_PLAY_BIRTH_HOLD`) |
| `spellVisualClearKit`, `spellVisualClearKitEx` | takes a kit off by kit id and spell id; the `Ex` form takes `WXL_SPELLVISUAL_CLEAR_DECAY` |
| `spellVisualGoEvents` | the last 64 spells that went off, with the units they hit (`WxlSpellVisualGoEvent`) |
| `setSpellVisualTicker` | the one per-frame tick the client calls (`WxlSpellVisualTickFn`; a `reset` call when the world is left) |
| `spellVisualSetProjectiles` | the table of spell visuals that have a second projectile (`WxlSpellVisualProjectile`) |

The module refuses to load on a core without `setSpellVisualTicker`; it uses `spellVisualClearKitEx` and `spellVisualSetProjectiles` when
the core has them.

### How a cast is followed

The module runs from `SpellVisualsTick` (once per frame, every `PollMs` it acts):

1. **Casters**: `spellAreaCasters` lists the units casting or channeling. A cast is a caster plus a spell; a pushback moves its start and end, so
   neither identifies it, and the same spell cast again is told by starting after the old cast's end.
2. **Precast and area kits** start once `spellAreaPendingCast` gives the cast's targets: the target unit (the caster itself for a cast with no target,
   none for a ground cast) and, for the area kit, the ground point, else under the target, else around the caster.
3. **Channel kit** goes on `channelObject` and follows it if it changes.
4. **A cast is over** when its cast bar's end time passes (the client can leave a unit's casting spell set longer), or the client drops the cast's
   targets; the same for a channel. Kits are then taken off.
5. **Cast kits** come from `spellVisualGoEvents`: a one-shot kit on each unit in the spell-go packet's hit list, at most `MaxTargets`.
6. **Leaving the world** calls the tick with `reset`: the module forgets what it played and calls nothing back (the effects went with their objects).

### Playing and clearing (the host)

* **Playing** is `CGObject_C::PlaySpellVisualKit`, the function the client plays every spell's kits with, so models, scales, attachments, particles,
  sounds and camera shakes are the DBCs'. The kit's own animation ids are never played on a target. A ground kit hangs on the caster's effect list
  and is placed with the position of the request. Looping kits use kit types 4 (on a unit) and 7 (at a ground point); one-shot kits use 0.
* **Clearing** goes through the object's effect list: effects with that kit id **and** spell id. Effects end through `OnSpellEffectClear`
  (the model plays its decay animation, sequence 159, if it has one, else it ends at once) unless `DecayOnClear=0`. A kit's **character
  procedures** (`CharProc` columns: tint 1, alpha fade 14) are kept on the unit outside that list and are released by spell id.
* **Area scaling**: `CEffect::m_wxlAreaRadius` makes a ground effect cover the spell's radius the way a dynamic object does: `radius / the model's
  bounding radius` (or the effect name's `AreaEffectSize` if the model has none) times the effect name's scale, applied in
  `CEffect::TransformPosition` once the model has loaded.
* **Birth, hold, decay**: `CEffect::WxlBeginBirthHold` plays the birth (127) if the model has it, then the hold (158) or stand (0) on a loop
  (`CGObject_C::BirthHoldHandler`); the clear plays the decay (159).
* **Safety**: calls into the client's kit code run behind SEH and a fault is logged and skipped; a fault inside the module switches it off for the
  session. At most `MaxEffects` looping kits are up at once.

### The second projectile

`Spell_C.cpp` (the spell-go handler) asks `PlanProjectiles` before it launches missiles. The plan comes from `SpellVisualProjectiles.h`:

* the row is found through the spell's `SpellVisualID`s; the second projectile is the row's `SecondProjectile`, else the spell's second
  `SpellVisualID` (not when the violence setting is below 2, which uses that id as the visual); no second visual means the client does what it
  always did, and so does a row that has none of the three projectile cells filled in;
* flags `0` both, `1` alternate (turns counted per caster and spell, forgotten when the world is left), `2` random (wins over `1`);
* the plan also carries `SecondPrecastKit` and `SecondCastKit` (checked against `SpellVisualKit.dbc`; an unknown id is logged and dropped) and `SecondProjectileMotion` (checked against `SpellMissileMotion.dbc`, same).

**The motion function.** `Spell_C.cpp` resolves the second projectile's motion as `SecondProjectileMotion`, or the first visual's `m_missileMotion` when that is 0, and passes it to `CMissile::WxlBeginSecondProjectile`. Until `WxlEndSecondProjectile`, `CMissile::WxlMissileMotion(visualMotion)` answers that motion instead of the visual's own, and the three `CGUnit_C::CreateMissile` overloads use it to install the motion script function (and the missile count of its record) on every missile they create. The first projectile is untouched.

**When the choice is made.** The second projectile's precast kit has to play while the cast bar runs, before the spell goes off, so the choice cannot wait
for the spell-go handler. `SpellVisualsHandleCastStart` calls `PlanProjectilesAtCastStart`, which makes the plan (the random draw, or whose turn it is
without taking it) and keeps it in the host, keyed by caster, spell and cast count. When the cast goes off, `PlanProjectiles` takes that stored plan
instead of choosing again (and only then counts an alternating spell's turn), so the precast kit, the projectile and the cast kit always agree and an
interrupted cast does not use up a turn. A plan older than two minutes, or one that finds no cast to match (an instant spell has no precast), is
ignored and the choice is made fresh. The `ExD 0x40000` variant is skipped at both ends, trajectory casts when the spell goes off.

**The two kits.** When the plan is not first-only, `SpellVisualsHandleCastStart` plays `SecondPrecastKit` on the caster as a type 4 kit for the spell
**instead of** the visual's own precast kit; `ClearSpellCastState` already clears the spell's type 4 kits, so it comes off when the cast ends. The
spell-go handler plays `SecondCastKit` as a type 0 kit on the caster instead of the visual's own cast kit. **Each kit falls back on its own:** with
no second kit (empty cell, or an id `SpellVisualKit.dbc` lacks) the visual's own precast or cast kit plays as always, even when the second projectile
is used. The kit that plays also decides the caster's cast animation: `SpellVisualsHandleCastStart` sets the casting flag when the played kit has animation
ids, and `CGUnit_C::GetSpellVisualKitAnim`, `GetPrecastStartAnim` and `ClearSpellCastState` ask `PrecastKitOverride` for the cast's second precast kit.
The `[Animation] ScalePrecastToCastTime` scaling (`Engine/Source/WXL/CastAnim.h`) applies to the effect models of the precast kit that plays, the second one
included: `CEffect::WxlPrecastSpeed` finds the kit through the visual's `PrecastKit` or `PrecastKitOverride`.

**Precast kit animation scaling.** `[Animation] ScalePrecastToCastTime` scales the animations of the effect models of the spell's precast kits (the visual
effects attached to the caster while it casts, and the module's target and ground precast kits), not the caster's own character animations.
`CEffect::WxlPrecastSpeed(sequence)` returns the speed of a sequence of an effect's model: 1 unless the effect belongs to a precast kit of a spell
being cast, and then the sequence length over the cast time (haste included) between `PrecastMinSpeed` and `PrecastMaxSpeed`, or the
`LoopShorterAnimations` variant. The caster is found two ways: for the caster's own precast kit (the visual's `PrecastKit`, or `PrecastKitOverride`), the
unit the effect is on whose cast is the effect's spell; for `TargetPrecastKit` and `TargetPrecastAreaKit`, which are played on other objects, the module
hands the caster to the host (`WxlSpellVisualPlay::precastCasterGuid`, appended to the struct and read only when `structSize` covers it), the host stores it
on each effect it creates (`CEffect::m_wxlScaleCaster`, before the sequences start), and `WxlPrecastSpeed` takes the cast time from that unit. The module
does not pass it for `TargetChannelKit`, so channel kits are never scaled. It is used where the sequence of the effect starts:
`CEffect::CreateModelFromEffect` (the stand), `WxlPlayFirstSequence` (the birth, hold or stand of a looping kit) and `CGObject_C::BirthHoldHandler` (birth
into hold or stand). The speed is fixed when each sequence starts. The cast, channel and impact kits and the decay played when the kit is cleared are not
scaled.

The handler then launches the first, the second or both. The missiles of the second projectile are created between
`CMissile::WxlBeginSecondProjectile` and `WxlEndSecondProjectile`, so each `CMissile` remembers its SpellVisual row (`m_wxlVisualId`) and impact kit
(`m_wxlImpactKit`); when it flies and lands (`FireMissiles`, `ReachedTarget`, `HitTarget`, `HitTargetAreaEffect`) it uses those instead of the spell's first
visual. A spell with no flight (speed 0) gets the same choice for its impact kits (`Spell_C_WxlPlaySecondImpact`). Trajectory casts and the
`ExD 0x40000` launch variant keep the client's single launch.

### Changes in the client

| File | Change |
|---|---|
| `Spell_C.cpp` / `.h` | `NoteSpellGo` records the hit list at spell-go; the choice at cast start and the second precast kit (`SpellVisualsHandleCastStart`); the dual projectile launch and the second cast kit; `Spell_C_WxlPlaySecondImpact` |
| `SpellVisuals.cpp` | calls the module tick from `SpellVisualsTick`, and `Reset` from `SpellVisualsClear` |
| `Missile_C.cpp` / `.h` | the `m_wxlVisualId` and `m_wxlImpactKit` tags and the helpers that choose a missile's visual and impact kit |
| `Effect_C.cpp` / `.h` | `m_wxlAreaRadius` scaling, `m_wxlBirth`, `WxlBeginBirthHold`, `WxlPlayFirstSequence` |
| `Object_C.cpp` / `.h` | `CGObject_C::BirthHoldHandler` |
| `CMakeLists.txt`, `Tools/WowClient/CMakeLists.txt` | the module's folder, and `wxl_spellvisualextra` in the client's module dependency list (without it a normal client build never builds the DLL) |

### Settings

`[SpellVisualExtra]` in `WXL\WXLSetup.ini`, read again when saved:

| Key | Default | Meaning |
|---|---|---|
| `Enabled` | 1 | 0: nothing is drawn and the table of second projectiles is emptied |
| `File` | `SpellVisualExtra.csv` | the sidecar (looked for in the WXL folder, then beside the executable) |
| `Own`, `Others` | 1, 1 | the active player's casts, every other visible unit's casts |
| `Precast`, `Cast`, `Channel`, `Area` | 1 | the four kit columns |
| `Projectiles` | 1 | the second projectile columns (`SecondProjectile`, `SecondImpactKit`, `SecondPrecastKit`, `SecondCastKit`, `SecondProjectileMotion`, `ProjectileFlags`) |
| `BirthAnimation` | 1 | birth, then hold or stand on a loop; 0 starts straight on the hold or stand |
| `DecayOnClear` | 1 | the decay animation plays when a kit is taken off; 0 removes it at once |
| `PollMs` | 33 | how often the casting units are looked at |
| `MaxEffects`, `MaxTargets` | 64, 16 | looping kits up at once, units one cast's cast kit goes on |
| `Debug` | 0 | log the decisions, what the client answered, and which projectile goes |

Logging is itself opt-in (`[Log] Enabled=1`) and everything is under the category `SVX`. With no sidecar the module costs one comparison per frame.

### Limits

* A ground kit is placed once, where the target stands when the precast begins; it does not follow a moving target.
* Looping kits are taken off by kit id and spell id: a kit the client itself plays for the same spell on the same unit would go with it. Use a kit of your own.
* Tints and fades are released by spell id, so the client's own tint or fade of that unit for the same spell goes too.
* The cast kit starts when the spell-go packet is handled, not when a missile lands.
* The precast and area kits wait until the client knows the cast's targets (a poll or two after the cast starts).
* The projectile held in hand during the precast is the first visual's; the second visual's own `PrecastKit` and `CastKit` (from its `SpellVisual.dbc` row) are not played: the second projectile's caster kits are the CSV's `SecondPrecastKit` and `SecondCastKit`.
* Trajectory casts keep the client's single launch and play no `SecondCastKit`; the client's cast-start code skips most of them, but give such spells no `SecondPrecastKit` to be safe.

### Testing

`sh Tools/WxlModuleTest/run_spell_visual_extra_tests.sh` builds the module and runs both test programs off Windows (g++): the parser, the module
against a fake core (precast, area, channel, cast hits, end of a cast, decay, birth, the second projectile table, hot reload, world leave) and the
projectile choice. The client-side code needs a Windows build and the game to be exercised.

Related client fix made along the way: projected-texture model batches (ground decals) used a clamped texture that smeared its edge texels
outward; `[Decals] ProjectedTextureBorder=1` (default) gives them a transparent border for alpha and additive blends (see `Engine/Source/WXL/DecalQuery.h`).

# wowdecomp

A C++ decompilation of the World of Warcraft 3.3.5a client (`Wow.exe`, build 12340, June 2010).

Join the discord for other clients and to show off some cool stuff you build.

https://discord.gg/DsZMGUD8aT

Every function is reconstructed from the original binary and keeps the address it came from in an
`// OFFSET:` tag, so each one can be compared against the original. The source tree follows the layout
of the original client (`Engine/Source/<Module>`, `WoW/Source/<Module>`, original file names).

x64 is the main target. Win32 still builds and is used to check struct layouts against the 32-bit
original.

## Progress

The percentages below measure how much of the original binary has a counterpart in this source tree. They do
**not** say how much of the game works, and the missing part is not missing gameplay: the client builds into a
complete executable and the game is 100% playable. Bugs could still be hiding, though; a ported function can behave differently
from the original.

Measured against the 12340 binary on 2026-10-15. A function counts as ported when its address is
tagged in the source.

| | Ported | Total | Share of the original |
|---|---:|---:|---:|
| Functions | 24,515 | 27,157 | 90.3% |
| Code bytes | 5,270,186 | 5,656,573 | 93.2% |

The total leaves out 658 functions that IDA identifies as compiler library code and 132 import thunks.
Most of the untagged remainder is code the build gets elsewhere: compiler-generated code (static
initializers, template instances) that our compiler emits on its own, C runtime helpers, and third-party
libraries that are linked from their upstream sources instead of being decompiled (FreeType, zlib, PCRE,
parts of FMOD Ex).

## Requirements

- Windows 10 or 11
- Visual Studio 2022 with the **Desktop development with C++** workload (MSVC v143 and a Windows SDK)
- CMake 3.10 or newer (the one that ships with Visual Studio works)
- For Win32 builds only: [NASM](https://www.nasm.us/), on `PATH` or passed as `-DNASM_EXECUTABLE=<path>`, and
  `DivxDecoder.dll` from your 3.3.5a client copied to `ThirdParty/DivxDecoder/` (the build copies it next to the
  executables; the x64 build uses its own decoder instead)
- A World of Warcraft **3.3.5a (12340)** client. No game data is included in this repository.

## Building

From a Developer PowerShell or any shell with `cmake` on `PATH`:

```powershell
git clone https://github.com/SatyPardus/wowdecomp.git
cd wowdecomp

# x64 (main target)
cmake -S . -B build/x64 -G "Visual Studio 17 2022" -A x64
cmake --build build/x64 --config Release --target WowClient --parallel

# Win32 (optional, needs NASM)
cmake -S . -B build/win32 -G "Visual Studio 17 2022" -A Win32
cmake --build build/win32 --config Release --target WowClient --parallel
```

In-source builds are refused, so keep the build directory separate (`build/` above).

The client is written to `bin/Win/`:

| Target | x64 | Win32 |
|---|---|---|
| `WowClient` | `WowClient64.exe` | `WowClient32.exe` |
| `Wow` | `Wow64.exe` | `Wow32.exe` |

`WowClient` is the client with a crash logger: it opens a console window and writes
`WowClient_crash.log` when the client crashes. `Wow` is the same client without it. You can also turn the
logger off in `WowClient` with `-DWOWCLIENT_CRASH_LOG=OFF`.

### Options

| CMake option | Default | Effect |
|---|---|---|
| `WOWDECOMP_DISABLE_SIGNATURE_CHECKS` | `OFF` | Skip the MPQ file and `.toc.sig` signature checks, so modified game data and interface files load |
| `WOWCLIENT_CRASH_LOG` | `ON` | Build `WowClient` with the crash logger |
| `WOWCLIENT_OUTPUT_OVERRIDE` | empty | Name the `WowClient` executable something other than `WowClient64` / `WowClient32` |

## Running

1. Copy the `Data` folder of your 3.3.5a client into `bin/Win/`, so you have `bin/Win/Data/`.
2. Point `Data/<locale>/realmlist.wtf` at the server you want to connect to.
3. Start `bin/Win/WowClient64.exe` (or `Wow64.exe`).

## Layout

| Path | Contents |
|---|---|
| `Engine/Source/` | Engine modules: Storm, Gx (Direct3D 9 / OpenGL), Model2, Frame/FrameXML UI, SoundEngine, Lua, ... |
| `WoW/Source/` | Game modules: objects, world rendering, UI, networking, database, glue screens |
| `WoW/Common/` | Code shared by the game modules |
| `ThirdParty/` | Libraries linked from their upstream sources |
| `Tools/WowClient/` | The `WowClient` executable target |
| `Tools/XvidDecoder/` | x64 movie decoder that replaces the original 32-bit `DivxDecoder.dll` |

## Special thanks

- [binana](https://github.com/thunderbrewhq/binana)
- [thunderbrew](https://github.com/thunderbrewhq/thunderbrew)
- [whoa](https://github.com/whoahq/whoa)
- TOMRUS, for the initial IDB
- Everyone who has reported bugs so far
- The WoW modding community
