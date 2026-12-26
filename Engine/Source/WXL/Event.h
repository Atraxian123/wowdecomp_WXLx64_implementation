// Event bus: the readable hook surface modules subscribe to. The core owns the detours.
// Copyright (C) 2026 WarcraftXL
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <cstdint>

/// Event bus: the core installs the detours and republishes them as named events. A module
/// Subscribe()s and never sees an address. A subscriber is a plain function pointer plus an opaque
/// user, so Emit() walks a flat vector with no std::function or vtable on the path. Each event
/// carries a typed POD args struct by const pointer.
namespace wxl::events
{
    /// Named events a module may subscribe to; each carries the args struct noted alongside it.
    enum class Event : uint32_t
    {
        OnModelLoadPre,  // a model's raw bytes are read, before parse (ModelLoadArgs)
        OnModelLoad,     // a model finished loading and is parsed     (ModelLoadArgs)
        OnM2SkinFinalize,// a model's skin profile is being finalized  (M2SkinFinalizeArgs)
        OnM2PerFrameUpdate, // per-render-ctx scene-graph update tick  (M2PerFrameUpdateArgs)
        OnBuildBonePalette, // bone-palette fill for one instance, post-engine (BuildBonePaletteArgs)
        OnFrame,         // per-frame Present                          (FrameArgs)
        OnEndScene,      // end of the frame, before present           (EndSceneArgs)
        OnDeviceLost,    // before IDirect3DDevice9::Reset frees DEFAULT resources (DeviceResetArgs)
        OnDeviceReset,   // after a successful IDirect3DDevice9::Reset  (DeviceResetArgs)
        OnUpdate,        // once-per-frame logic tick, with delta time (UpdateArgs)
        OnWorldRender,   // per-frame world draw pass                  (WorldRenderArgs)
        OnWorldRenderEnd,// world -> UI boundary, the post-fx slot     (WorldRenderEndArgs)
        OnLiquidRender,  // a liquid render pass is about to draw       (LiquidRenderArgs)
        OnM2BatchDraw,   // one M2 triangle batch is drawing           (M2BatchDrawArgs)
        OnM2SetupBatchAlpha, // an M2 batch's alpha/material is set up (M2SetupBatchAlphaArgs)
        OnRibbonDraw,    // a ribbon emitter is about to draw          (RibbonDrawArgs)
        OnInput,         // window input message (swallowable)         (InputArgs)
        OnWorldClick,    // a world click resolved to a point/object   (WorldClickArgs)
        OnAdtChunkBuild, // an ADT map chunk is being built            (AdtChunkArgs)
        OnWmoRootLoad,   // a WMO root buffer is read, before the walk (WmoRootLoadArgs)
        OnWmoGroupLoad,  // a WMO group buffer is read, before the walk(WmoGroupLoadArgs)
        OnTextureUpload, // a texture is about to upload to the device (TextureUploadArgs)
        OnBlpLoad,       // a BLP texture was requested by name           (BlpLoadArgs)
        OnObjectUpdate,  // a server object create/update batch parsed     (ObjectUpdateArgs)
        OnObjectDestroy, // an object is about to despawn                  (ObjectDestroyArgs)
        OnTargetChanged, // the player's target was set via the API        (TargetChangedArgs)
        OnSoundPlay,     // a UI/world sound is about to play              (SoundPlayArgs)
        OnDoodadSpawn,   // a placed map doodad (CMapDoodad) was built (DoodadSpawnArgs)
        OnItemSlotChange,// a character model slot received an item    (ItemSlotChangeArgs)
        OnItemSlotClear, // a character model equipment slot was cleared(ItemSlotClearArgs)
        OnHandItemAttached, // a held weapon/shield/ranged item was (re)attached or removed (HandItemAttachedArgs)
        OnWeaponVisualChange, // a unit's mainhand/offhand/ranged visible-item entry field was written
                              // (WeaponVisualChangeArgs)
        OnItemDisplayLookup, // a native ItemDisplayInfo row lookup by id just succeeded
                              // (ItemDisplayLookupArgs)
        OnCreatureDisplayChange, // UNIT_FIELD_DISPLAYID was committed for some object
                              // (CreatureDisplayChangeArgs)
        OnCreatureModelResolve, // a CreatureModelData row was resolved while rebuilding a creature's
                              // visible model (CreatureModelResolveArgs)
        OnCreatureModelBuilt, // a unit's creature model (or its mount's) was created for a display id
                              // (CreatureModelBuiltArgs)
        OnWorldEnter,    // the world/map finished loading, in-world   (WorldEnterArgs)
        OnWorldLeave,    // the world/map is being torn down           (WorldLeaveArgs)
        OnBeforeHostLaunch, // the DLL is about to launch the asset host (HostLaunchArgs)
        OnM2BatchDrawPre, // one M2 triangle batch is about to draw; a subscriber may stop the native draw (M2BatchDrawPreArgs)
        OnWorldOpaqueDone,// opaque world drawn, nothing transparent yet  (WorldOpaqueDoneArgs)
        Count
    };

    // Typed args, passed by const void* and reinterpreted by the subscriber for its event.

    /** @brief Args for OnModelLoadPre and OnModelLoad. */
    struct ModelLoadArgs      { void* model; };
    /**
     * @brief Args for OnM2SkinFinalize, fired before the native finalize sizes its parallel batch
     *        blocks; the window to rebuild a material/texunit contract a modern skin omits (read the
     *        header and skin via wxl::game::m2::Header / Skin). The header arrays are raw pointers here.
     */
    struct M2SkinFinalizeArgs { void* model; };
    /** @brief Args for OnFrame. */
    struct FrameArgs          { void* device; };
    /** @brief Args for OnUpdate, fired once per frame with the frame delta and timestamp. */
    struct UpdateArgs         { float dt; uint32_t timeMs; };
    /** @brief Args for OnEndScene. */
    struct EndSceneArgs       { void* device; };
    /**
     * @brief Args for OnDeviceLost (fired before the engine resets the D3D9 device -- e.g. a window resize --
     *        while every D3DPOOL_DEFAULT resource must be released) and OnDeviceReset (fired after a successful
     *        reset, so a subscriber recreates them). params is the D3DPRESENT_PARAMETERS* the reset (re)creates with.
     */
    struct DeviceResetArgs    { void* device; void* params; };
    /** @brief Args for OnWorldRender. */
    struct WorldRenderArgs    { void* device; };
    /**
     * @brief Args for OnWorldRenderEnd. When supersampling is active, superSampleSource is the factor-sized
     *        offscreen world surface (IDirect3DSurface9*) the world rendered into and ssaaFactor is its scale
     *        relative to the native backbuffer; a subscriber downsamples that surface into the native
     *        backbuffer. superSampleSource is null (and ssaaFactor 1.0) when supersampling is off. depthSource
     *        is the readable (INTZ) world depth surface (IDirect3DSurface9*) for depth-using effects, or null
     *        when no readable depth was bound this frame. proj is an optional row-major float[16] projection
     *        override (same layout as the in-world camera projection global) for depth-using effects: the world
     *        boundary leaves it null (the subscriber reads the live world camera), while the glue boundary
     *        passes the glue scene's projection, whose camera is not in the world camera globals.
     */
    struct WorldOpaqueDoneArgs { void* device; const float* projection; float minZ, maxZ;
                                 float viewLeft, viewTop, viewRight, viewBottom;
                                 const float* lights; uint32_t lightCount; uint32_t* replaced; };
    struct WorldRenderEndArgs { void* device; void* superSampleSource; float ssaaFactor; void* depthSource; const float* proj;
                                float viewLeft, viewTop, viewRight, viewBottom; /* the world's rectangle, 0..1, y down */ };
    /**
     * @brief Args for OnLiquidRender, fired before the native liquid pass draws. passType is 0 for the
     *        main pass, 1 for the secondary; instanceCount is the visible liquid instances in this pass;
     *        transform is the shared liquid transform forwarded to each instance. Read-only.
     */
    struct LiquidRenderArgs  { void* bank; void* transform; int passType; uint32_t instanceCount; };
    /**
     * @brief Args for OnM2BatchDraw, fired just after the native draw with the same draw parameters,
     *        so a subscriber can re-issue the draw while the vertex/index buffers are still bound.
     */
    struct M2BatchDrawArgs
    {
        void*    device;
        void*    model;
        int      primType;
        int      baseVertex;
        uint32_t minIndex;
        uint32_t numVerts;
        uint32_t startIndex;
        uint32_t primCount;
    };
    /**
     * @brief Args for OnM2BatchDrawPre, fired just BEFORE the native draw of an M2 batch. Setting *skip stops that draw; OnM2BatchDraw
     *        still follows with the same parameters and the buffers bound, so the subscriber that skipped it draws the batch itself.
     */
    struct M2BatchDrawPreArgs { void* device; void* model; bool* skip; };
    /**
     * @brief Args for OnM2SetupBatchAlpha, fired just after the native setter chose the alpha-test
     *        reference from the blend mode; a subscriber may re-push the reference
     *        (wxl::game::m2::PushAlphaRef) for the model and blend mode it recognizes. blendMode 1 is
     *        alpha key. model may be null, in which case the subscriber skips.
     */
    struct M2SetupBatchAlphaArgs { void* model; uint16_t blendMode; };
    /**
     * @brief Args for OnRibbonDraw, fired before the native draw; a subscriber sets *useMultiTexture
     *        true to request the single-pass multi-texture combine for a ribbon of >= 3 layers (the
     *        core binds the extra layers and folds the passes into one). useMultiTexture is never null
     *        and starts false.
     */
    struct RibbonDrawArgs { void* emitter; uint32_t layerCount; bool* useMultiTexture; };
    /**
     * @brief Args for OnInput; a subscriber that consumes the message sets *handled true, which makes
     *        the core swallow it so the game does not also react. handled is never null. Args are
     *        otherwise read-only.
     */
    struct InputArgs         { uint32_t message; uintptr_t wparam; uintptr_t lparam; bool* handled; };
    /**
     * @brief Args for OnWorldClick, fired on a mouse button when the cursor ray hits the world (not when
     *        the click was consumed by a UI subscriber). hitType is 2 for an M2/doodad, 3 for terrain or
     *        WMO; x/y/z is the world hit point; objLo/objHi is the engine object handle (zero for terrain).
     */
    struct WorldClickArgs    { uint32_t message; int hitType; float x; float y; float z; void* objLo; void* objHi; };
    /** @brief Args for OnAdtChunkBuild. */
    struct AdtChunkArgs      { void* chunk; uint32_t layerCount; };
    /**
     * @brief Args for OnWmoRootLoad, fired after the WMO root buffer is read and before the native chunk
     *        walk; the window to reshape the root in place (read/replace the buffer via wxl::game::wmo).
     */
    struct WmoRootLoadArgs   { void* root; };
    /**
     * @brief Args for OnWmoGroupLoad, fired after a WMO group buffer is read and before the native
     *        sub-chunk walk; the window to reshape the group in place (read/replace via wxl::game::wmo).
     */
    struct WmoGroupLoadArgs  { void* group; };
    /** @brief Args for OnTextureUpload. */
    struct TextureUploadArgs { void* texture; uint32_t width; uint32_t height; };
    /**
     * @brief Args for OnBlpLoad, fired after a by-name texture request resolves. name is the full virtual
     *        path requested (match case-insensitively, slash-normalized); handle is the resolved texture
     *        handle (may be null on failure). Fires on every reference, cached or not. Read-only.
     */
    struct BlpLoadArgs       { const char* name; void* handle; };
    /**
     * @brief Args for OnObjectUpdate, fired after a server update message is parsed (a batch of objects
     *        created or field-updated). packet is the inbound message reader (cursor already consumed);
     *        opcode is the message opcode. Read-only.
     */
    struct ObjectUpdateArgs  { void* packet; int opcode; };
    /**
     * @brief Args for OnObjectDestroy, fired before an object despawns while it is still resident. packet
     *        holds the object GUID and an on-death flag; opcode is the message opcode. Read-only.
     */
    struct ObjectDestroyArgs { void* packet; int opcode; };
    /**
     * @brief Args for OnTargetChanged, fired after the target-set API applied a new target. scriptState is
     *        the script state the call ran on; read the applied target GUID via wxl::game (kTargetGuid).
     */
    struct TargetChangedArgs { void* scriptState; };
    /**
     * @brief Args for OnSoundPlay, fired before a UI/world sound plays. scriptState is the script state
     *        the call ran on; the sound id/name is on its stack. Read-only.
     */
    struct SoundPlayArgs     { void* scriptState; };
    /** @brief Args for OnDoodadSpawn; read the transform via wxl::game::doodad. */
    struct DoodadSpawnArgs   { void* doodad; };
    /** @brief Args for OnItemSlotChange; charModelObj is the CharModelObject, modelSlot is the internal
     *         model slot index (maps to an equipment category), itemDataPtr points to the item data block. */
    struct ItemSlotChangeArgs { void* charModelObj; uint32_t modelSlot; void* itemDataPtr; };
    /** @brief Args for OnItemSlotClear; charModelObj is the CharModelObject, equipSlotWow is the
     *         WoW equipment slot index (EQUIPMENT_SLOT_* constants, 0-18). */
    struct ItemSlotClearArgs  { void* charModelObj; uint32_t equipSlotWow; };
    /**
     * @brief Args for OnHandItemAttached, fired by CCharacterComponent::AddHandItem after it has attached a held
     *        item, and by RemoveHandItem when one is taken off.
     *        model is the character's own CM2Model (the parent the item attaches to); invSlot is the WoW
     *        inventory slot (15 main hand, 16 off hand, 17 ranged); attachLink is the attachment id used
     *        (0 shield, 1 right hand, 2 left hand, 26+ sheath points, -1 none); displayId is the item's
     *        ItemDisplayInfo id, or 0 when the item was removed; sheathed is true when attached at a sheath point.
     */
    struct HandItemAttachedArgs { void* model; uint32_t invSlot; int32_t attachLink; uint32_t displayId; bool sheathed; bool removed; };
    /**
     * @brief Args for OnWeaponVisualChange. Fires for EVERY object in range whose visible-item entry
     *        field is written, including the initial full-sync when a unit enters view (not only live
     *        equip changes) -- this is when the client itself learns the value, not a semantic "just
     *        equipped" event.
     *        unit is the owning object pointer, or null if kUnitFieldArrayOffset (offsets/game/Unit.hpp)
     *        has not been set yet.
     *        slot is 0 = mainhand, 1 = offhand, 2 = ranged.
     *        itemEntry is the new item entry ID now in that slot (0 = slot cleared).
     */
    struct WeaponVisualChangeArgs { void* unit; uint32_t slot; uint32_t itemEntry; };
    /**
     * @brief Args for OnItemDisplayLookup; fires after a native ItemDisplayInfo row-by-id lookup
     *        (db2::itemdisplayinfo::kLookup) succeeds, for every caller of that lookup -- the
     *        client's own model loader included, not just this module's own resolution calls (which
     *        go through wxl::runtime::game::ItemDisplayInfoLookupNative() instead and never reach
     *        here -- see that function's doc comment). displayId is the id that was looked up;
     *        record points at the just-filled row buffer (db2::itemdisplayinfo::kRecordSize bytes,
     *        field offsets are the kOff* constants in offsets/game/DB2.hpp). A subscriber may
     *        overwrite fields in place -- e.g. swap a Model1/Model2 string pointer for a virtual
     *        path -- before the lookup's original caller reads them.
     */
    struct ItemDisplayLookupArgs { uint32_t displayId; void* record; };
    /**
     * @brief Args for OnCreatureDisplayChange; fires when UNIT_FIELD_DISPLAYID or
     *        UNIT_FIELD_NATIVEDISPLAYID is committed for any unit (see unit::kFieldUnitDisplayId /
     *        kFieldUnitNativeDisplayId in offsets/game/Unit.hpp) -- covers `.creature transform`,
     *        any other server-driven display change, and (unconfirmed) possibly players too, since
     *        these are generic per-object fields, not creature-specific at the engine level. unit
     *        is the object whose field array the write landed in (unit_ptr = fieldArrayBase -
     *        kUnitFieldArrayOffset, same derivation as WeaponVisualChangeArgs); displayId is the
     *        newly committed value; native is true when this came from NATIVEDISPLAYID rather than
     *        the rendered DISPLAYID field -- a subscriber only interested in what's actually drawn
     *        should ignore native==true events.
     */
    struct CreatureDisplayChangeArgs { void* unit; uint32_t displayId; bool native; };
    /**
     * @brief Args for OnCreatureModelResolve; fires whenever the client resolves a CreatureModelData
     *        row while building/rebuilding a creature's visible model (see
     *        db2::creaturemodeldata::kResolveMerge in offsets/game/DB2.hpp) -- covers every way a
     *        creature's model gets resolved, confirmed to be the single, centralized choke point via
     *        "find references" (one call site client-wide). displayId is captured one step earlier,
     *        at creaturedisplayinfo::kCaptureDisplayId, and carried forward -- it is the key you want
     *        for a sidecar override table, NOT modelId: several CreatureDisplayInfo rows (different
     *        texture-variant recolors of one creature) commonly share a single ModelId, so a
     *        modelId-keyed override can't tell them apart, while displayId can. modelId comes from the
     *        CreatureModelData row itself (0 if the ModelId lookup failed -- subscribers should check
     *        record before touching it).
     *
     *        IMPORTANT: unlike ItemDisplayLookupArgs::record (a caller-owned stack copy -- see
     *        ItemDisplayInfo::kLookup's doc comment in DB2.hpp), record here is NEVER the live,
     *        shared db2::creaturemodeldata::kIdTable row -- it is a private scratch copy the emitter
     *        (GameHooks.cpp's OnCreatureModelResolveMergeCaptured) makes specifically so subscribers
     *        have somewhere safe to write. A subscriber may freely overwrite record's ModelName field
     *        (creaturemodeldata::kOffModelName) in place with a virtual path; the emitter detects the
     *        change and redirects the resolve to it without ever touching the real table row.
     *        Writing ModelName on the real row used to be the documented pattern here and was a bug:
     *        several displayIds sharing one ModelId would permanently corrupt each other's ModelName
     *        for the rest of the process, since the "live" row is shared and persistent, not per-call.
     */
    struct CreatureModelResolveArgs { uint32_t displayId; uint32_t modelId; void* record; };
    /**
     * @brief Args for OnCreatureModelBuilt; fired by CGUnit_C::UpdateDisplayInfo after it created the unit's
     *        model for a CreatureDisplayInfo row, and by CGUnit_C::CreateUnitMount after it created the mount's
     *        (mount = true). model is the new CM2Model instance (the same handle OnBuildBonePalette later
     *        reports for it); displayId is the CreatureDisplayInfo id that was drawn; fileName is the model
     *        file the instance was created from (CreatureModelData ModelName, a virtual path for a baked
     *        variant), valid only for the duration of the call. Unlike OnCreatureDisplayChange this names the
     *        MODEL INSTANCE, so a module can tell two units that share one model file apart.
     */
    struct CreatureModelBuiltArgs { void* model; uint32_t displayId; bool mount; const char* fileName; };
    /** @brief Args for OnM2PerFrameUpdate; renderCtx is the per-instance render context that the
     *         scene graph is updating — fires once per visible M2 instance per frame. */
    struct M2PerFrameUpdateArgs { void* renderCtx; };
    /** @brief Args for OnBuildBonePalette; fires after the engine fills the per-instance bone palette
     *         from the current animation pose, immediately before the batch draw uploads it to the
     *         vertex shader. renderCtx is the M2Instance whose bone palette was just written.
     *         Subscribers may overwrite bone matrices here to override the engine's pose. */
    struct BuildBonePaletteArgs { void* renderCtx; };
    /** @brief Args for OnWorldEnter. */
    struct WorldEnterArgs    { uint32_t mapId; };
    /** @brief Args for OnWorldLeave. */
    struct WorldLeaveArgs    { uint32_t mapId; };
    /**
     * @brief Args for OnBeforeHostLaunch; a subscriber may set *cancel true to suppress the
     *        auto-launch (e.g. it manages the host itself). exePath is the path about to be launched.
     *        cancel is never null and starts false. Fired once, before the CreateProcess.
     */
    struct HostLaunchArgs    { const char* exePath; bool* cancel; };

    using Handler = void (*)(void* user, const void* args);

    /**
     * @brief Subscribes a handler to an event, called cold at startup.
     * @param e        event to subscribe to.
     * @param handler  function pointer invoked on Emit.
     * @param user     opaque pointer passed back to the handler.
     */
    void Subscribe(Event e, Handler handler, void* user);

    /**
     * @brief Publishes an event to its subscribers in subscription order, called by the core's detours.
     * @param e     event to publish.
     * @param args  typed args struct for the event, passed by const pointer.
     */
    void Emit(Event e, const void* args);

    /**
     * @brief Reports whether an event has at least one subscriber.
     *
     * For a per-draw detour, checking this before building the args struct skips the whole emission
     * when nothing listens. Subscription happens at module load, before the render hooks run, so the
     * unsynchronized read is stable by the time a hot path consults it.
     * @param e  event to test.
     * @return true when Emit(e, ...) would invoke at least one handler.
     */
    bool Any(Event e);

    /// Number of handlers subscribed to an event.
    uint32_t SubscriberCount(Event e);

    /// Name of an event for log lines ("OnModelLoadPre", ...); "Event#N" for unnamed ones.
    const char* EventName(Event e);

    /**
     * @brief Counts one firing of an event at its hook point, whether or not anything listens.
     *
     * The decomp's hook sites call this so WXL.log can show which hooks the engine actually reaches:
     * the first few firings of each event are logged, and the counters are dumped periodically. An event
     * that never appears is a hook point the game never runs, which is the first thing to rule out.
     */
    void NoteFired(Event e);

    /// Writes every event's fired count and subscriber count to WXL.log.
    void DumpStats();
}
