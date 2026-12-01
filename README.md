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
- Extra spell visuals through a `SpellVisualExtra.csv` sidecar (module `wxl_spellvisualextra.dll`): per SpellVisual.dbc id, SpellVisualKit.dbc kits drawn on the targets while the caster precasts, when the spell goes off, while it channels, and on the target area during the precast, plus an optional second projectile per spell (both at once, by turns, or at random). See `Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md` and the implementation notes below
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

all configuration files are in the <root>/WXL folder

KNOWN ISSUES:
- Otlines now fail to show instead of completely screwing up the image when they fail to render after loading screens
- Sometimes it crashes when exiting the game. Cause unknown, it might be because I filled my client with gigabites of random patches.

## Spell visual extras (`SpellVisualExtra.csv`): implementation

Adds extra spell visuals on the **targets** of a spell (and a **second projectile**) from a sidecar file, without touching the DBCs. The
client already draws a spell's own kits on its caster and its impact kit on the targets; this adds kits at moments the DBC has no column
for. User-level documentation (columns, behaviour, settings, troubleshooting) is in
`Engine/Source/WXLModules/SpellVisualExtra/SpellVisualExtra.md`; this section is about how it is built.

### What it does

`WXL\SpellVisualExtra.csv` has one row per `SpellVisual.dbc` id (the `SpellVisualID` of the spell in `Spell.dbc`; a spell finds its row
through either of its two ids). Every kit column is a `SpellVisualKit.dbc` id, 0 or empty for none. The file is read again whenever it is saved.

| Column | Effect |
|---|---|
| `TargetPrecastKit` | looping kit on the target of the cast while the caster precasts; removed when the cast bar ends |
| `TargetCastKit` | one-shot kit on every unit the spell hit, when it goes off |
| `TargetChannelKit` | looping kit on the target of the channel while the caster channels |
| `TargetPrecastAreaKit` | looping ground kit on the target area during the precast (like the area kit of Blizzard or Consecration), scaled to the spell's radius |
| `SecondProjectile`, `SecondImpactKit`, `ProjectileFlags` | a second projectile and its impact kit; flags `0` both every time, `1` alternate, `2` random |

Looping kits play their model's **birth** animation, then its **hold** (or **stand**) on a loop, and the **decay** when taken off.

### Where the code is

| Part | Files | Role |
|---|---|---|
| Module (`wxl_spellvisualextra.dll`) | `Engine/Source/WXLModules/SpellVisualExtra/` | reads the ini and the sidecar, decides which kit goes where and when. Built against the SDK only (`Engine/Source/WXL/Sdk`) |
| Sidecar parser | `SpellVisualExtraCsv.h` | plain function over text: separators `;` `,` tab, optional header, comments, bad cells and rows named by line |
| Core host | `Engine/Source/WXLApi/SpellVisualHost.cpp/.h` | the module's engine access: spell visual ids, playing and clearing kits with the client's own code, the spells that went off, the second projectile table |
| Client-facing calls | `Engine/Source/WXLApi/SpellVisualRender.h` | what the client calls (`Tick`, `Reset`, `NoteSpellGo`, `PlanProjectiles`) without the module API header |
| Projectile choice | `Engine/Source/WXLApi/SpellVisualProjectiles.h` | which projectile goes this time; plain C++ over plain data |
| Module API | `Engine/Source/WXL/Sdk/wxl_api.h`, `Engine/Source/WXLApi/ApiTable.cpp` | the table members and structs below |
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
* flags `0` both, `1` alternate (turns counted per caster and spell, forgotten when the world is left), `2` random (wins over `1`).

The handler then launches the first, the second or both. The missiles of the second projectile are created between
`CMissile::WxlBeginSecondProjectile` and `WxlEndSecondProjectile`, so each `CMissile` remembers its SpellVisual row (`m_wxlVisualId`) and impact kit
(`m_wxlImpactKit`); when it flies and lands (`FireMissiles`, `ReachedTarget`, `HitTarget`, `HitTargetAreaEffect`) it uses those instead of the spell's first
visual. A spell with no flight (speed 0) gets the same choice for its impact kits (`Spell_C_WxlPlaySecondImpact`). Trajectory casts and the
`ExD 0x40000` launch variant keep the client's single launch.

### Changes in the client

| File | Change |
|---|---|
| `Spell_C.cpp` / `.h` | `NoteSpellGo` records the hit list at spell-go; the dual projectile launch; `Spell_C_WxlPlaySecondImpact` |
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
| `Projectiles` | 1 | the second projectile columns |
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
* The projectile held in hand during the precast is the first visual's; the second visual's precast and cast kits are not played.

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
