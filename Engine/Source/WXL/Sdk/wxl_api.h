/*
 * WarcraftXL module API (ABI 1), for the 64-bit client.
 * Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
 *
 * A module is a DLL in <client folder>\WXL\Modules\ that talks to the core through the table below and
 * through nothing else: no engine header, no import library of the client, no C++ type crosses the
 * boundary, so a module never has to be rebuilt because the engine's structs changed, and it can be
 * built with any compiler that makes 64-bit Windows DLLs.
 *
 * What a module exports (see WXL_DEFINE_MODULE_ABI below for the first one):
 *
 *     uint32_t WxlModuleAbiVersion(void);                        the ABI it was built against
 *     int      WxlModuleInit(const WxlApi*, WxlModuleInfo*);     0 = loaded, anything else = refuse
 *     void     WxlModuleShutdown(void);                          optional, called at exit
 * all declared WXL_MODULE_API (unmangled C names).
 *
 * Rules of the boundary
 *   - Only C types cross it. Memory is freed by the side that allocated it: a buffer the core hands out
 *     (readFile) goes back through freeBuffer, never free() / delete in the module.
 *   - Strings are UTF-8 / ASCII, NUL-terminated, valid only for the duration of the call.
 *   - Exceptions must not leave a module function or a handler.
 *   - Handlers run on whatever thread the engine fires the event on (the animate threads, for
 *     OnBuildBonePalette): a module guards its own state.
 *   - A virtual file provider copies its bytes into a buffer the core allocates (WxlServeSink).
 *   - The table only ever grows at its end. A module checks WXL_API_HAS(api, member) before it calls a
 *     member that is newer than ABI 1.0.
 *   - A model "instance" and a loaded "model" are opaque handles: a module compares them, keeps them as
 *     map keys, hands them back to the API, and never dereferences them.
 */
#ifndef WXL_API_H
#define WXL_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The module API is for the 64-bit client only. (A 32-bit build of the client defines
 * WXL_ALLOW_32BIT_HEADER to compile the declarations; it neither builds the API table nor loads a module.) */
#ifndef WXL_ALLOW_32BIT_HEADER
#  ifdef __cplusplus
static_assert(sizeof(void*) == 8, "WXL modules are 64-bit only");
#  else
_Static_assert(sizeof(void*) == 8, "WXL modules are 64-bit only");
#  endif
#endif

#define WXL_ABI_VERSION 1u

#if defined(_WIN32)
#  define WXL_EXPORT __declspec(dllexport)
#else
#  define WXL_EXPORT __attribute__((visibility("default")))
#endif
/* a module's exported functions: unmangled C names, whatever language the module is written in */
#ifdef __cplusplus
#  define WXL_MODULE_API extern "C" WXL_EXPORT
#else
#  define WXL_MODULE_API WXL_EXPORT
#endif

/* ---- events ----------------------------------------------------------------------------------- */

/* Events are subscribed by NAME, so a module keeps working when the core adds events. A handler gets
 * the opaque pointer given to subscribe() and a const pointer to that event's args struct. */
typedef void (*WxlEventHandler)(void* user, const void* args);

#define WXL_EVENT_MODEL_LOAD_PRE     "OnModelLoadPre"
#define WXL_EVENT_MODEL_LOAD         "OnModelLoad"
#define WXL_EVENT_BUILD_BONE_PALETTE "OnBuildBonePalette"
#define WXL_EVENT_UPDATE             "OnUpdate"
#define WXL_EVENT_WORLD_ENTER        "OnWorldEnter"
#define WXL_EVENT_WORLD_LEAVE        "OnWorldLeave"
#define WXL_EVENT_ITEM_SLOT_CHANGE   "OnItemSlotChange"
#define WXL_EVENT_ITEM_SLOT_CLEAR    "OnItemSlotClear"
#define WXL_EVENT_HAND_ITEM_ATTACHED "OnHandItemAttached"
#define WXL_EVENT_CREATURE_MODEL_BUILT "OnCreatureModelBuilt"
#define WXL_EVENT_M2_SKIN_FINALIZE   "OnM2SkinFinalize"
#define WXL_EVENT_M2_PER_FRAME       "OnM2PerFrameUpdate"
#define WXL_EVENT_END_SCENE          "OnEndScene"
#define WXL_EVENT_M2_BATCH_DRAW      "OnM2BatchDraw"
#define WXL_EVENT_M2_BATCH_DRAW_PRE  "OnM2BatchDrawPre"
#define WXL_EVENT_DEVICE_LOST        "OnDeviceLost"
#define WXL_EVENT_DEVICE_RESET       "OnDeviceReset"
#define WXL_EVENT_WORLD_RENDER_END   "OnWorldRenderEnd"
#define WXL_EVENT_WORLD_OPAQUE_DONE  "OnWorldOpaqueDone"

/* OnModelLoadPre (a model's raw bytes are read, before parse) and OnModelLoad (parsed): `model` is the
 * engine's model object, an opaque handle. */
typedef struct WxlModelLoadArgs { void* model; } WxlModelLoadArgs;
/* OnBuildBonePalette: the engine has just filled the bone palette of one model instance. A subscriber may
 * overwrite it through writePalette. Handlers run in subscription order, and modules load after the
 * built-in extensions, so a module sees the palette after they have had their say. */
typedef struct WxlBuildBonePaletteArgs { void* instance; } WxlBuildBonePaletteArgs;
/* OnUpdate: once per frame. */
typedef struct WxlUpdateArgs { float dt; uint32_t timeMs; } WxlUpdateArgs;
/* OnWorldEnter / OnWorldLeave */
typedef struct WxlWorldArgs { uint32_t mapId; } WxlWorldArgs;

/* The character-model events (used by the equip module). `charModelObj` / `cmo` is the client's character
 * component, an opaque handle: ask cmoInfo for what a module may know about it. */
/* OnItemSlotChange: a character model slot received an item. itemDataPtr is opaque: itemDataDisplayId reads it. */
typedef struct WxlItemSlotChangeArgs { void* charModelObj; uint32_t modelSlot; void* itemDataPtr; } WxlItemSlotChangeArgs;
/* OnItemSlotClear: a character model equipment slot was cleared; equipSlotWow is the WoW slot index 0-18. */
typedef struct WxlItemSlotClearArgs { void* charModelObj; uint32_t equipSlotWow; } WxlItemSlotClearArgs;
/* OnHandItemAttached: a held item was attached or removed. model is the character's own instance; invSlot 15 main
 * hand, 16 off hand, 17 ranged; attachLink 0 shield, 1 right hand, 2 left hand, 26+ sheath points, -1 none. */
typedef struct WxlHandItemAttachedArgs { void* model; uint32_t invSlot; int32_t attachLink; uint32_t displayId; uint8_t sheathed; uint8_t removed; } WxlHandItemAttachedArgs;
/* OnCreatureModelBuilt: a unit's creature model (mount = 0) or its mount's model (mount = 1) was created for a
 * CreatureDisplayInfo row. model is the new instance (the handle OnBuildBonePalette reports for it); displayId is the
 * CreatureDisplayInfo id that was drawn; fileName is the model file it was created from (a virtual path for a baked
 * variant), valid only during the call. */
typedef struct WxlCreatureModelBuiltArgs { void* model; uint32_t displayId; uint8_t mount; const char* fileName; } WxlCreatureModelBuiltArgs;
/* OnM2SkinFinalize: a loaded model's skin profile is about to be finalized (the window to filter geosets). */
typedef struct WxlM2SkinFinalizeArgs { void* model; } WxlM2SkinFinalizeArgs;
/* OnM2PerFrameUpdate: the per-frame scene-graph tick of one model instance. */
typedef struct WxlM2PerFrameUpdateArgs { void* instance; } WxlM2PerFrameUpdateArgs;

/* The render events (used by the outline module). `device` is the live IDirect3DDevice9*. */
/* OnEndScene: the frame's last EndScene, before Present; the place to composite into the frame. */
typedef struct WxlEndSceneArgs { void* device; } WxlEndSceneArgs;
/* OnM2BatchDraw: fired from the device's indexed draw for each model batch, just after the engine's own draw; model
 * is the instance being drawn (compare it, or its parents, with handles from the engine access calls) and the draw
 * parameters are the ones that draw used, so a module can issue the same draw again into its own target. */
typedef struct WxlM2BatchDrawArgs
{
    void*    device;
    void*    model;
    int32_t  primType;
    int32_t  baseVertex;
    uint32_t minIndex;
    uint32_t numVerts;
    uint32_t startIndex;
    uint32_t primCount;
} WxlM2BatchDrawArgs;
/* OnM2BatchDrawPre: fired from the device's indexed draw for each model batch the renderer names (see ghostSetRendererActive), just BEFORE
 * the engine's own draw. A subscriber that sets *skip to 1 stops that draw; OnM2BatchDraw still follows with the same parameters and the
 * buffers bound, so the subscriber draws the batch itself there. Only set it when you are going to draw: the batch is otherwise missing. */
typedef struct WxlM2BatchDrawPreArgs
{
    void*    device;
    void*    model;
    uint8_t* skip;
} WxlM2BatchDrawPreArgs;
/* OnDeviceLost: fired before the client resets the device, while every D3DPOOL_DEFAULT resource must be released.
 * OnDeviceReset: after a successful reset, when a module recreates them. params is the D3DPRESENT_PARAMETERS*. */
typedef struct WxlDeviceResetArgs { void* device; void* params; } WxlDeviceResetArgs;
/* OnWorldRenderEnd: the 3D world is drawn, floating names, chat bubbles and the interface are not; the scene is still
 * open. view* is the world's rectangle as fractions of render target 0, y downward (the device cannot be asked for its
 * viewport). superSampleSource, depthSource and proj are reserved (null) and ssaaFactor is 1. Direct3D 9 only. */
typedef struct WxlWorldRenderEndArgs
{
    void*        device;
    void*        superSampleSource;
    float        ssaaFactor;
    void*        depthSource;
    const float* proj;
    float        viewLeft, viewTop, viewRight, viewBottom;
} WxlWorldRenderEndArgs;
/* OnWorldOpaqueDone: the opaque world is in the colour and depth buffers; liquids, particles, effects and the interface
 * are not. projection is the native D3D9 matrix (16 floats, row-major, row vectors), minZ/maxZ the viewport depth range
 * the world was drawn with, view* as in WxlWorldRenderEndArgs. Direct3D 9 only. */
typedef struct WxlWorldOpaqueDoneArgs
{
    void*        device;
    const float* projection;
    float        minZ, maxZ;
    float        viewLeft, viewTop, viewRight, viewBottom;
    /* The frame's point lights in view space, 8 floats each: x, y, z, radius, r, g, b, unused. replaced is
     * written by a subscriber: 1 when it has drawn them, so the client stops lighting with them itself. */
    const float* lights;
    uint32_t     lightCount;
    uint32_t*    replaced;
} WxlWorldOpaqueDoneArgs;

/* ---- files ------------------------------------------------------------------------------------ */

typedef struct WxlBuffer
{
    void*  data;
    size_t size;
} WxlBuffer;

/* A module can answer a file open with bytes it holds (virtual files). The core calls the provider for every
 * open, before it looks in the archives, so a provider must reject a name it does not own cheaply.
 *
 * The bytes go into a buffer the CORE allocates: call sink->reserve(sink->ctx, size) for a writable block of
 * exactly `size` bytes, copy the file into it, return 1. Return 0 (without calling reserve) for a name that is
 * not yours. Nothing is allocated in one DLL and freed in another. A provider may be entered again on the
 * same thread while it is serving (its own populate reads real files through the client, which asks the
 * providers again): guard its state accordingly. Handlers run on loader threads. */
typedef struct WxlServeSink
{
    void* ctx;
    void* (*reserve)(void* ctx, size_t size);   /* NULL when the core could not allocate */
} WxlServeSink;
typedef int (*WxlFileProviderFn)(void* user, const char* name, const WxlServeSink* sink);

/* "Is this name a virtual path one of your providers minted?" Used by isVirtualKey for the other modules. */
typedef int (*WxlVirtualKeyFn)(void* user, const char* name);

/* ---- model instances -------------------------------------------------------------------------- */

/* readInstance / readBones / writePalette return 0 on success, otherwise the step that stopped them.
 * 12 and 13 ("not loaded yet" / "animation not ready") and 6 (fewer than 2 bones) are ordinary. */
enum
{
    WXL_READ_OK             = 0,
    WXL_READ_NO_MODEL       = 1,   /* the instance has no loaded model */
    WXL_READ_NO_SCENE       = 2,
    WXL_READ_NO_PALETTE     = 3,
    WXL_READ_NO_HEADER      = 4,
    WXL_READ_NO_BONE_COUNT  = 5,
    WXL_READ_BONE_COUNT     = 6,   /* fewer than 2 bones, or more than WXL_MAX_BONES */
    WXL_READ_NO_BONES       = 7,
    WXL_READ_NO_CLOCK       = 8,
    WXL_READ_NO_SCENE_MAT   = 9,
    WXL_READ_NO_OWN_MAT     = 10,
    WXL_READ_NO_PATH        = 11,
    WXL_READ_NOT_PARSED     = 12,  /* the model file is not fully loaded and parsed yet */
    WXL_READ_NOT_ANIMATED   = 13   /* the instance's animation data is not ready yet */
};

#define WXL_MAX_BONES 256
#define WXL_PATH_MAX  260

typedef struct WxlInstanceView
{
    uint32_t    structSize;        /* sizeof(WxlInstanceView), set by the caller */
    uint32_t    boneCount;
    uint32_t    clockMs;           /* the scene clock the engine animates with, milliseconds */
    uint32_t    reserved;
    const void* model;             /* opaque id of the loaded model file behind the instance */
    float       sceneMatrix[16];   /* camera space -> world (the engine's inverse view matrix). It is a mirror:
                                      never decompose it. Row-vector layout, translation in [12..14]. */
    float       ownMatrix[16];     /* the instance's own matrix in camera space, same layout */
    char        path[WXL_PATH_MAX];/* the model's path as the engine keyed it (a virtual path for minted models) */
} WxlInstanceView;

/* ---- virtual paths ---------------------------------------------------------------------------- */

/* The core owns the virtual-file table that makes the client open a model that does not exist on disk: a
 * model's bytes patched in memory (geosets kept, textures and materials replaced, mirrored...) and served
 * under a minted path. These are its public entry points. */
typedef int (*WxlVPathLazyResolver)(const char* normalizedVirtualPathName);   /* 1 = baked it, the open can go on */

typedef struct WxlVPathGlobal
{
    uint32_t        structSize;          /* sizeof(WxlVPathGlobal), set by the caller */
    const char*     realMdxPath;         /* the real model the bytes come from */
    uint32_t        itemDisplayId;
    const char*     texPath;
    const char*     materialPatchSpec;   /* "TextureType=Path|TextureType=Path|..." or NULL */
    const uint16_t* geoIds;              /* geosets to keep, or NULL for all */
    uint32_t        geoCount;
    int             evictable;
    char*           outVirtualPath;      /* receives the minted path, or NULL */
    size_t          outVirtualPathSz;
    const char*     evictionPool;        /* "Creature" when NULL */
    int             forceBake;
    int             mirrorAcrossY;
    const char*     keySuffix;           /* NULL for none */
} WxlVPathGlobal;

/* ---- engine access (for the equip module) ----------------------------------------------------- */

/* Everything here is a plain number or an opaque handle. The core reads the client's structures under SEH and
 * answers with a status; a handle that has died (a freed instance) gives an error or an empty answer, never a fault. */

typedef struct WxlModelInfo
{
    uint32_t    structSize;        /* sizeof(WxlModelInfo), set by the caller */
    uint32_t    flags;             /* the instance's init flags: bit 0 = animation data ready, bit 18 = attached with force */
    uint32_t    boneCount;         /* bones in the loaded model; 0 when it is not loaded yet or the count is implausible */
    uint32_t    parsed;            /* 1 when the model file is completely loaded and parsed */
    void*       shared;            /* opaque id of the loaded model file; NULL once the instance is dead */
    void*       scene;             /* opaque: the scene that owns the instance (createModel is called on it) */
    void*       parent;            /* opaque: the instance this one is attached to; NULL for a root */
    const void* palette;           /* opaque: the live bone palette, NULL before it exists. Never dereference it */
    /* Appended: filled only when structSize covers it (a module built before it passes the smaller size and is answered as before). */
    uint32_t    attachId;          /* the attachment point of `parent` the instance hangs on (0 shield, 1 right hand, 2 left hand, 5/6 shoulders, 11 head, 53 waist ...);
                                      0xFFFFFFFF when it has no parent or the id is unknown */
} WxlModelInfo;
#define WXL_MODELINFO_V1_SIZE  (offsetof(WxlModelInfo, palette) + sizeof(((WxlModelInfo*)0)->palette))   /* the size before attachId */

typedef struct WxlBoneInfo
{
    uint32_t nameCrc;
    int32_t  boneId;               /* the key-bone id, -1 for none */
    int32_t  parent;               /* parent bone index, -1 for none */
} WxlBoneInfo;

/* readBoneInfo fills `bones` with min(boneCount, maxBones) records and `lookup` (the key-bone -> bone table) with
 * min(lookupCount, maxLookup) entries; boneCount / lookupCount are the real sizes. */
typedef struct WxlBoneRead
{
    uint32_t     structSize;       /* sizeof(WxlBoneRead), set by the caller */
    uint32_t     maxBones;
    WxlBoneInfo* bones;
    uint32_t     maxLookup;
    uint16_t*    lookup;
    uint32_t     boneCount;        /* out */
    uint32_t     lookupCount;      /* out */
    uint32_t     bonesOk;          /* out: 1 when the model has a readable bone table */
    uint32_t     lookupOk;         /* out: 1 when it has a readable key-bone lookup */
} WxlBoneRead;

typedef struct WxlCmoInfo
{
    uint32_t structSize;           /* sizeof(WxlCmoInfo), set by the caller */
    uint32_t race;                 /* ChrRaces id */
    uint32_t gender;               /* 0 male, 1 female */
    uint32_t reserved;
    void*    model;                /* the character's own model instance (opaque), NULL when it has none */
} WxlCmoInfo;

#define WXL_ITEM_TEXT 260
typedef struct WxlItemDisplayInfo
{
    uint32_t structSize;           /* sizeof(WxlItemDisplayInfo), set by the caller */
    char     modelName[2][WXL_ITEM_TEXT];     /* empty string for none */
    char     modelTexture[2][WXL_ITEM_TEXT];
    char     icon2[WXL_ITEM_TEXT];            /* the record's second inventory-icon field */
} WxlItemDisplayInfo;

typedef struct WxlOutlineUnit
{
    const void* model;
    uint32_t    reaction;          /* 0 hostile, 1 neutral, 2 friendly */
    uint32_t    isPlayer;
} WxlOutlineUnit;

/* What the minimap is tracking, for the outline: kind says why it is tracked. */
#define WXL_TRACKED_OBJECT   1u   /* a game object: a resource node (minerals, herbs, treasure, ...) or a mailbox */
#define WXL_TRACKED_CREATURE 2u   /* a creature the tracking spells show (beasts, humanoids, undead, ... hidden ones) */
#define WXL_TRACKED_NPC      3u   /* an NPC of the kind picked in the tracking menu (vendors, trainers, innkeepers, ...) */
typedef struct WxlOutlineTracked
{
    const void* model;
    uint32_t    kind;
} WxlOutlineTracked;

/* The held-item model resolver: may replace the file name the client loads for a held weapon (a bare file name; the
 * client prepends its folder). 1 = out holds a replacement. 2 = out holds a replacement and the ItemDisplayInfo record's own
 * ModelTexture is not used either (the sidecar alone decides: [Weapons] CsvOnly). Appended: a core without it reads 2 as 1. */
typedef int (*WxlHandItemResolverFn)(uint32_t displayId, uint32_t invSlot, char* out, size_t outSize);
/* 1 when the instance is drawn with a mirrored (handedness-flipping) palette, so the renderer swaps the cull direction. */
typedef int (*WxlMirroredModelQueryFn)(const void* model);

/* ---- the spell area module's engine access --------------------------------------------------- */

/* The ground areas of spells (Blizzard, a cone breath, a chain's first jump ...) are drawn by the spell area module
 * with the client's own projected-texture pass. The module decides what to draw and how; the core answers what the
 * object manager, the spell data and the Gx device know. Guids are the game's 64-bit guids. */

/* A dynamic object on the ground (Blizzard, Consecration, Death and Decay ...). Far sight foci are not listed. */
typedef struct WxlSpellAreaDynObject
{
    uint64_t guid;
    uint64_t casterGuid;
    uint32_t spellId;
    float    radius;            /* yards, as the server sent it */
    uint32_t casterIsPlayer;    /* 1 when the caster is the active player */
    uint32_t casterKnown;       /* 1 when the caster is a visible unit (casterHostile means something only then) */
    uint32_t casterHostile;     /* 1 when the caster's reaction toward the player is unfriendly or worse */
    uint32_t reserved;
} WxlSpellAreaDynObject;

/* A visible unit that is casting or channeling, the active player included (isPlayer). Times are the client's
 * millisecond clock (the same one the render callback gets as nowMs); an end time in the past means "not any more". */
typedef struct WxlSpellAreaCaster
{
    uint64_t guid;
    uint64_t target;            /* what the unit has targeted, 0 for none */
    uint64_t channelObject;     /* the target of the channel, 0 for none */
    uint32_t isPlayer;
    uint32_t hostile;
    uint32_t castSpell, castStartMs, castEndMs;
    uint32_t channelSpell, channelEndMs;
} WxlSpellAreaCaster;

/* What a spell's three effects say, with the radii worked out for the caster (its level and, for the active player,
 * the radius modifiers of talents and auras: the ones the targeting circle uses). radius 0 = none. */
typedef struct WxlSpellAreaEffects
{
    int32_t effect[3];
    int32_t targetA[3];
    int32_t targetB[3];
    float   radius[3];
    int32_t chainTargets[3];
} WxlSpellAreaEffects;

#define WXL_SPELLAREA_TARGET_DEST 0x40u   /* WxlSpellAreaPending.targetFlags: the cast has a ground point */
/* The targets of a cast that is in progress. */
typedef struct WxlSpellAreaPending
{
    uint32_t targetFlags;
    float    dest[3];
    uint64_t objectTarget;      /* 0 for none */
} WxlSpellAreaPending;

/* One draw: a square of `2 * half` yards centred on pos, the texture stretched over it, laid on the terrain inside the
 * box's height. A texture's front (row 0) points along `facing` when rotate is 1. */
typedef struct WxlSpellAreaDraw
{
    uint32_t structSize;        /* sizeof(WxlSpellAreaDraw), set by the caller */
    void*    texture;           /* from spellAreaCreateTexture */
    float    pos[3];
    float    half;
    float    facing;            /* radians */
    uint32_t rotate;
    uint8_t  r, g, b, a;
    uint32_t triFlags;          /* the ones the render callback was given */
    uint32_t projectFlags;
    float    halfHeight;        /* how far above and below `pos` the ground still takes the picture; 0 = the core's own choice
                                   (half the radius, 4 .. 20 yards). Ignored when structSize does not reach this field. */
} WxlSpellAreaDraw;

/* A spell that has just gone off (SMSG_SPELL_GO), kept for a few seconds so the module can show where an instant spell hit.
 * `instant` is 1 when the spell has no cast time and no channel (Thunder Clap, Arcane Explosion, Cone of Cold ...): the
 * spells that never show up as a cast in progress. sequence counts up from 1; ask for what came after the last one seen. */
typedef struct WxlSpellAreaCastEvent
{
    uint64_t sequence;
    uint64_t casterGuid;
    uint64_t objectTarget;      /* what the cast was aimed at, 0 for none */
    uint32_t spellId;
    uint32_t instant;
    uint32_t castFlags;
    uint32_t targetFlags;       /* WXL_SPELLAREA_TARGET_DEST set: dest is the ground point */
    float    dest[3];
    uint32_t atMs;              /* the client's millisecond clock when the packet was handled */
    uint32_t casterIsPlayer;
    uint32_t casterHostile;
    uint32_t delayMs;           /* the missile's flight time from the packet, 0 when it carried none */
    uint32_t reserved;
} WxlSpellAreaCastEvent;

/* The spells a spell triggers (Spell.dbc EffectTriggerSpell), by how they are triggered. */
#define WXL_SPELLAREA_TRIGGER_MISSILE  1u   /* TRIGGER_MISSILE (grenades): the spell goes off where the missile lands */
#define WXL_SPELLAREA_TRIGGER_PERIODIC 2u   /* an aura that casts the spell every `periodMs` (PERIODIC_TRIGGER_SPELL) */
#define WXL_SPELLAREA_TRIGGER_CAST     3u   /* TRIGGER_SPELL: the spell goes off together with this one */
typedef struct WxlSpellAreaTrigger
{
    uint32_t kind;              /* WXL_SPELLAREA_TRIGGER_* */
    uint32_t spellId;           /* the triggered spell (it exists in Spell.dbc) */
    uint32_t periodMs;          /* periodic only: milliseconds between casts, 0 when the record has none */
    uint32_t effectIndex;       /* 0..2: the effect of the triggering spell */
} WxlSpellAreaTrigger;

typedef struct WxlSpellAreaTriggers
{
    float               speed;      /* the triggering spell's missile speed in yards per second, 0 for none */
    uint32_t            count;      /* entries used in trigger[] */
    WxlSpellAreaTrigger trigger[3];
} WxlSpellAreaTriggers;

/* An aura on a visible unit that casts a spell periodically. */
typedef struct WxlSpellAreaAura
{
    uint64_t holderGuid;        /* the unit that carries it */
    uint64_t casterGuid;        /* who put it there, 0 when not known */
    uint32_t spellId;           /* the aura's spell */
    uint32_t casterIsPlayer;
    uint32_t casterHostile;
    uint32_t reserved;
} WxlSpellAreaAura;

/* Called from the world render, beside the client's own spell cursor shadow: once after the opaque pass with
 * (0x200122, 5) and once after the transparent ones with (0x20000, 4) (the second leaves the doodads out so nothing is
 * drawn twice). Draw from it with spellAreaDraw, nowhere else. */
typedef void (*WxlSpellAreaRenderFn)(void* user, uint32_t triFlags, uint32_t projectFlags, uint32_t nowMs);

/* ---- engine access for the spell visual extra module ------------------------------------------------------------ */
/* The client plays a spell's visuals as "kits": rows of SpellVisualKit.dbc that name models for the head, chest, hands, the
 * ground ... (SpellVisualEffectName.dbc gives each its file and scale). The module decides which kit goes on which unit or
 * ground point and when; the core plays and clears it with the client's own kit code, so models, scales, attachments,
 * animations and sounds are exactly what the DBCs say. Guids are the game's 64-bit guids. */
/* The client's kit types (SPELL_VISUAL_KIT_TYPE) a module may ask for. They decide how long the effects live. */
#define WXL_SPELLVISUAL_KIT_ONCE       0u   /* plays once and fades, on a unit (what a cast kit does) */
#define WXL_SPELLVISUAL_KIT_AREA_ONCE  3u   /* plays once and fades, at a ground point */
#define WXL_SPELLVISUAL_KIT_LOOP       4u   /* loops until cleared, on a unit (what a precast kit does) */
#define WXL_SPELLVISUAL_KIT_AREA_LOOP  7u   /* loops until cleared, at a ground point */
#define WXL_SPELLVISUAL_MAX_HITS       32
/* WxlSpellVisualPlay.flags */
#define WXL_SPELLVISUAL_PLAY_BIRTH_HOLD 0x1u /* the kit's models play their birth animation if they have one, then their hold (or stand) on a loop;
                                                the decay is played by spellVisualClearKitEx with WXL_SPELLVISUAL_CLEAR_DECAY. For looping kits */
/* spellVisualSetProjectiles: WxlSpellVisualProjectile.flags */
#define WXL_SPELLVISUAL_PROJ_ALTERNATE 0x1u  /* the spell's two projectiles take turns: one the first time it goes off, the other the second ... */
#define WXL_SPELLVISUAL_PROJ_RANDOM    0x2u  /* each time it goes off one of the two is picked at random (wins over ALTERNATE when both are set) */
/* spellVisualClearKitEx flags */
#define WXL_SPELLVISUAL_CLEAR_DECAY    0x1u /* an effect whose model has a decay animation plays it before it goes (what the client does when
                                               an aura ends); without it every effect vanishes at once */
/* spellVisualPlayKit's request. The effects belong to `hostGuid`'s object (they are drawn on it and die with it). With
 * atPosition = 0 they are drawn on that object: a unit's head, hands, base ... With atPosition = 1 they are drawn at pos
 * (world coordinates) and `hostGuid` is only the object that carries them (use the caster). The kit's own animation ids are
 * never played: they belong to the caster of a spell, not to its targets. */
typedef struct WxlSpellVisualPlay
{
    uint32_t structSize;        /* sizeof(WxlSpellVisualPlay), set by the caller */
    uint32_t spellId;           /* the spell the kit is played for (the sound, flags and clearing key on it) */
    uint32_t kitId;             /* SpellVisualKit.dbc id */
    uint32_t kitType;           /* WXL_SPELLVISUAL_KIT_* */
    uint64_t hostGuid;
    uint32_t atPosition;
    float    pos[3];
    float    radius;            /* ground kits: yards. The kit's effects on the ground are scaled so their model covers this radius,
                                   the way a dynamic object (Blizzard, Consecration) is: radius over the model's bounding radius
                                   (or the effect name's AreaEffectSize), times the effect name's scale. 0 = no scaling */
    uint32_t flags;             /* WXL_SPELLVISUAL_PLAY_*, 0 for none (this was reserved and always 0: an older module is unaffected) */
    uint64_t precastCasterGuid; /* 0 = none. For a looping kit that is the PRECAST kit of a spell cast by this unit (a target's or a ground precast kit):
                                   with [Animation] ScalePrecastToCastTime=1 the animations of its effect models are scaled to that cast's time.
                                   Read only when structSize covers it, so an older module is unaffected */
} WxlSpellVisualPlay;
/* ---- ghost effects (see the ghost* members of WxlApi) ------------------------------------------------ */
#define WXL_GHOST_TYPE_PLAIN    0u    /* alpha, height ramp and a monochrome tint */
#define WXL_GHOST_TYPE_FRESNEL  1u    /* plus an unlit sheen on the polygons that face away from the camera */
#define WXL_GHOST_KEEP_REPLACE  0u    /* the effect replaces the model */
#define WXL_GHOST_KEEP_OVERLAY  1u    /* the model stays, the effect is blended over it */
#define WXL_GHOST_KEEP_FADE     3u    /* overlay, and the model underneath follows the effect's alpha and ramp, as far as the effect has faded in (2 is not assigned) */
/* The application point of an effect (WxlGhostEffect::applicationPoint, the ApplicationPoint column of VisualEffectsExtra.csv) is a bitmask of the parts of a unit's
   model tree the effect is on. 0 = the whole tree: mount, rider, gear and everything attached, as it always was. */
#define WXL_GHOST_POINT_MOUNT     1u            /* bit 0: the mount (the root model of a mounted unit) */
#define WXL_GHOST_POINT_BODY      2u            /* bit 1: the body of the character, plus the armor models attached to it: belt buckle, collections, helms and shoulders */
#define WXL_GHOST_POINT_MAINHAND  4u            /* bit 2: the main-hand and two-handed weapon models */
#define WXL_GHOST_POINT_OFFHAND   8u            /* bit 3: the off-hand weapon model (held in the left hand, or on its sheath) */
#define WXL_GHOST_POINT_RANGED    16u           /* bit 4: the ranged weapon model */
#define WXL_GHOST_POINT_SHIELD    32u           /* bit 5: the shield model (held, or on its sheath) */
#define WXL_GHOST_POINT_QUIVER    64u           /* bit 6: the quiver or ammo model */
#define WXL_GHOST_POINT_OTHER     0x80000000u   /* bit 31, the last one: every other model of the unit's tree (a pet's, an unknown attachment's ...), which are only reached by this bit or by an effect of the whole unit */
#define WXL_GHOST_POINT_MASK      (WXL_GHOST_POINT_MOUNT | WXL_GHOST_POINT_BODY | WXL_GHOST_POINT_MAINHAND | WXL_GHOST_POINT_OFFHAND | WXL_GHOST_POINT_RANGED | \
                                   WXL_GHOST_POINT_SHIELD | WXL_GHOST_POINT_QUIVER | WXL_GHOST_POINT_OTHER)   /* every bit that is assigned; the others are dropped (and said) when the csv is read */
/* Which batches of a unit's model tree a WxlGhostState layer is for: WXL_GHOST_SCOPE_ALL (0) = every batch; otherwise a bitmask of the parts below (the same bits as
   WXL_GHOST_POINT_*). The layers of a part are only the effects that are on it. */
#define WXL_GHOST_SCOPE_ALL       0u
#define WXL_GHOST_SCOPE_MOUNT     WXL_GHOST_POINT_MOUNT
#define WXL_GHOST_SCOPE_BODY      WXL_GHOST_POINT_BODY
#define WXL_GHOST_SCOPE_MAINHAND  WXL_GHOST_POINT_MAINHAND
#define WXL_GHOST_SCOPE_OFFHAND   WXL_GHOST_POINT_OFFHAND
#define WXL_GHOST_SCOPE_RANGED    WXL_GHOST_POINT_RANGED
#define WXL_GHOST_SCOPE_SHIELD    WXL_GHOST_POINT_SHIELD
#define WXL_GHOST_SCOPE_QUIVER    WXL_GHOST_POINT_QUIVER
#define WXL_GHOST_SCOPE_OTHER     WXL_GHOST_POINT_OTHER
typedef struct WxlGhostEffect
{
    uint32_t id;                /* the effect's id (VisualEffectsExtra.csv) */
    float    alpha;             /* opacity once fully ramped up, 0..1 */
    float    ramp;              /* fraction (0..1) of the model's height, from the bottom, over which the opacity rises from 0 to alpha; 0 = no ramp */
    uint32_t colorArgb;         /* the tint, 0xAARRGGBB */
    uint32_t type;              /* WXL_GHOST_TYPE_* */
    float    fresnelPower;      /* how tight the sheen hugs the edges (higher = thinner) */
    float    fresnelIntensity;  /* how bright it is */
    uint32_t fadeMs;            /* fade in when it starts, fade out when it ends; 0 = none */
    uint32_t durationMs;        /* for the cast moment of the module: how long it lasts (the core does not use it) */
    uint32_t keepModel;         /* WXL_GHOST_KEEP_*: 1 = the unit's normal model stays and the effect is blended over it; 0 = the effect replaces the model (what is faded is
                                   see-through); 3 = blended over the model, which takes the same alpha and ramp, fading in and out with the effect */
    uint32_t fresnelColorArgb;  /* the sheen's color, 0xAARRGGBB; 0 = the default: the tint, half way to white */
    /* A color that shifts over time. Appended: a core that has colorShiftMs treats a module that stops at fresnelColorArgb as not shifting. */
    uint32_t colorShiftMs;      /* 0 = colorArgb stays; else the tint goes colorCycleArgb[0] -> [1] -> [2] -> [0] again, a whole round in this many ms, from when the effect began on the unit */
    uint32_t colorCycleArgb[3]; /* the three colors of that round, 0xAARRGGBB */
    uint32_t fresnelColorShiftMs;       /* the same for the sheen (only when fresnelColorArgb is set; else the sheen follows the shifting tint) */
    uint32_t fresnelColorCycleArgb[3];
    /* Appended: WXL_GHOST_POINT_* bits: 0 = the effect is on the whole unit (mount, rider, gear and everything attached); otherwise only on the parts whose bits are set
       (a mount-only effect is 1). On those parts it takes priority over the effects of the whole unit, and it does nothing while none of its parts is there (the mount
       of a unit that is not mounted, say). A core without this field treats the effect as 0. (Named mountOnly, 0 or 1, before it became a mask.) */
    uint32_t applicationPoint;
    /* Appended: a texture that takes the place of the model's own environment maps (the texture units the client reads by the direction the surface faces, as a
       metal or glass shine; ghostBatchEnvUnits says which units of a batch they are). Nothing is laid over the model. "" = none. A core without these fields has none. */
    char     overlayTexture[96];        /* path of the texture (a .blp the client can open) */
    float    overlayIntensity;          /* how bright it is; 1 = as it is in the file */
    float    overlayScrollX, overlayScrollY;   /* the texture moves over the surface: texture lengths per second, either sign */
    /* Appended: 1 = the effect has no color (the Color cell is empty): the shell keeps the model's own colors, not the grayscale tinted by the color. 0 = as before. */
    uint32_t keepColors;
    /* Appended: what the overlay texture does. 0 = an additive layer of the effect on every surface batch (read by the direction the surface faces, its own alpha
       multiplies what it adds); 1 = it takes the place of the model's own environment maps (a batch with none shows no texture). */
    uint32_t textureMode;
} WxlGhostEffect;
/* One layer of the effect of a unit right now, as ghostStates reports it (fade, and the share the layer has while one effect hands over to another,
 * already folded into alpha). A unit has one entry, or two or more while it hands over; they come oldest first, which is the order to draw them in. `model` is the root of the unit's model
 * tree (a mount, else the unit's own model): a batch belongs to it when its model, followed through its parents, ends at `model`. */
typedef struct WxlGhostState
{
    const void* model;
    float       alpha;
    float       ramp;
    uint32_t    colorArgb;
    uint32_t    type;
    float       fresnelPower;
    float       fresnelIntensity;
    uint32_t    keepModel;      /* the effect's keepModel (WXL_GHOST_KEEP_*) */
    float       fade;           /* the layer's weight on the unit, 0..1 (how far it has faded in or out, and its share while one effect hands over to another): alpha is the
                                   effect's own alpha times this. Appended: read it only from a core that has it (it is in every core that has WXL_GHOST_KEEP_FADE) */
    uint32_t    fresnelColorArgb;   /* the effect's fresnelColorArgb: 0 = the default, the tint half way to white */
    uint32_t    scope;              /* WXL_GHOST_SCOPE_*: which batches of the unit the layer is for (0 = all, else a bitmask of parts). Appended: read it only from a core that has it */
    /* Appended: the layer's environment texture (see WxlGhostEffect: the overlay* fields). overlayTexture is the client's IDirect3DBaseTexture9*, NULL when the effect has none or it is not loaded
       (yet): never release it. overlayIntensity already has the layer's fade in it; overlayU / overlayV are where the texture has moved to (0..1, wrapped). */
    void*       overlayTexture;
    float       overlayIntensity;
    float       overlayU, overlayV;
    uint32_t    keepColors;         /* the effect's keepColors. Appended: read it only from a core that has it */
    uint32_t    textureMode;        /* the effect's textureMode. Appended: read it only from a core that has it */
    const void* mount;              /* the unit's mount (then it is `model` too), NULL when the unit is not mounted: `model` is then the character itself. Appended */
} WxlGhostState;
/* A visible unit that carries an aura of one of the asked spells. */
typedef struct WxlGhostAuraHolder
{
    uint64_t unit;
    uint64_t caster;            /* who cast the aura, 0 when the client does not know */
    uint32_t spellId;
    uint32_t reserved;
} WxlGhostAuraHolder;

/* A spell that has just gone off (SMSG_SPELL_GO), with the units it hit. The core keeps the last 64. sequence counts up from 1. */
typedef struct WxlSpellVisualGoEvent
{
    uint64_t sequence;
    uint64_t casterGuid;
    uint64_t objectTarget;      /* what the cast was aimed at, 0 for none */
    uint32_t spellId;
    uint32_t targetFlags;       /* WXL_SPELLAREA_TARGET_DEST set: dest is the ground point */
    float    dest[3];
    uint32_t atMs;              /* the client's millisecond clock when the packet was handled */
    uint32_t casterIsPlayer;    /* 1 when the caster is the active player */
    uint32_t hitCount;          /* entries used in hit[] (the packet's hit targets, at most WXL_SPELLVISUAL_MAX_HITS) */
    uint32_t reserved;
    uint64_t hit[WXL_SPELLVISUAL_MAX_HITS];
} WxlSpellVisualGoEvent;
/* One spell visual that has a second projectile (see spellVisualSetProjectiles). */
typedef struct WxlSpellVisualProjectile
{
    uint32_t visualId;          /* SpellVisual.dbc id of the row (a spell finds it through either of its two SpellVisualID) */
    uint32_t secondVisual;      /* SpellVisual.dbc id the second projectile is taken from; 0 = the spell's own second SpellVisualID (Spell.dbc) */
    uint32_t secondImpactKit;   /* SpellVisualKit.dbc id played on the target when the second projectile lands; 0 = that visual's own impact kit */
    uint32_t secondPrecastKit;  /* SpellVisualKit.dbc id played on the caster during the precast instead of the visual's own precast kit, when the second projectile is queued for this cast; 0 = the visual's own precast kit */
    uint32_t secondCastKit;     /* SpellVisualKit.dbc id played on the caster instead of the visual's own cast kit, when the spell goes off and the second projectile is played; 0 = the visual's own cast kit */
    uint32_t secondMotion;      /* SpellMissileMotion.dbc id (the motion function) the second projectile flies with; 0 = the first projectile's motion function */
    uint32_t flags;             /* WXL_SPELLVISUAL_PROJ_*; 0 = both projectiles, and both impact kits, every time */
} WxlSpellVisualProjectile;
/* The module's per-frame tick, called once per frame from the client's spell visual update with the client's millisecond
 * clock. reset = 1 instead when the world is being left (loading screen, logout): the effects are gone with their objects, so
 * the module forgets what it played and calls nothing back. Everything else of the module runs from here. */
typedef void (*WxlSpellVisualTickFn)(void* user, uint32_t nowMs, uint32_t reset);
/* ---- the table -------------------------------------------------------------------------------- */

typedef struct WxlApi
{
    uint32_t abiVersion;           /* WXL_ABI_VERSION of the core */
    uint32_t structSize;           /* sizeof(WxlApi) in the core: members past it do not exist */

    /* log: one finished line in a category; the core adds the time and the thread. logThrottle is the same
     * rate limiter the core uses (first N occurrences, then one per `every`). */
    void (*log)(const char* category, const char* message);
    int  (*logThrottle)(const char* key, uint32_t first, uint32_t every);

    /* events: 0 on success, nonzero for an unknown event name */
    int  (*subscribe)(const char* eventName, WxlEventHandler handler, void* user);

    /* WXLSetup.ini, in the WXL folder beside the client executable. iniGetString returns 1 when the key exists. */
    int      (*iniGetString)(const char* section, const char* key, char* out, size_t cap);
    int      (*iniGetInt)(const char* section, const char* key, int defaultValue);
    int      (*iniGetBool)(const char* section, const char* key, int defaultValue);
    uint64_t (*iniStamp)(void);    /* last-write time of the ini, 0 when unknown: changes when it is saved */

    /* files: reads a file the way the client does (archives, then loose files under Data\), quietly: a
     * miss is the normal answer for most probes. Returns 1 and fills *out, which goes back through
     * freeBuffer; returns 0 when the file is not there. */
    int  (*readFile)(const char* name, WxlBuffer* out);
    void (*freeBuffer)(WxlBuffer* buffer);

    /* virtual paths minted by the equip/creature extensions: 1 when the name is one of them */
    int  (*isVirtualKey)(const char* name);

    /* model instances */
    int  (*readInstance)(void* instance, WxlInstanceView* out);
    /* palette: boneCount x 16 floats (the bone matrices); parents: boneCount x int16 (-1 = none);
     * pivots: boneCount x 3 floats. Any of the three may be NULL. count must equal the instance's bone count. */
    int  (*readBones)(void* instance, uint32_t count, float* palette, int16_t* parents, float* pivots);
    int  (*writePalette)(void* instance, const float* palette, uint32_t count);

    /* ---- added after the first model-instance members; check WXL_API_HAS before using ---- */

    /* the client's working directory (where WXL.log and loose sidecars live) */
    const char* (*workingDirectory)(void);

    /* virtual paths (see above). vpathPopulate is the per-character variant, keyed by the character-model
     * object `cmo`; the global ones are keyed by display id. */
    int  (*vpathPopulateGlobal)(const WxlVPathGlobal* params);
    int  (*vpathPopulateGlobalSharedKey)(const char* keySourcePath, const char* byteSourcePath, uint32_t itemDisplayId,
                                         const char* texPath, const char* materialPatchSpec, const uint16_t* geoIds,
                                         uint32_t geoCount, char* outVirtualPath, size_t outVirtualPathSz);
    int  (*vpathPopulate)(void* cmo, const char* realMdxPath, const uint16_t* geoIds, uint32_t geoCount,
                          const char* texPath, uint32_t variantKey, const char* materialPatchSpec);
    void (*vpathEvictCmo)(void* cmo);
    void (*vpathRegisterLazyResolver)(WxlVPathLazyResolver resolver);
    int  (*vpathDecodeGlobalVirtualKey)(const char* virtualPathName, char* outNormPath, size_t outNormPathSz,
                                        uint32_t* outDisplayId);

    /* services: one module offers a table of C function pointers, another looks it up by name when it needs
     * it (so load order does not matter and a missing provider is a NULL answer). The table must outlive
     * the process's use of it; the core never looks inside. */
    int         (*registerService)(const char* name, const void* table, size_t size);
    const void* (*getService)(const char* name, size_t* size);

    /* ---- added after the services: check WXL_API_HAS(api, member) before using one ---- */

    /* virtual files: the provider is asked for every file open, before the archives. Providers run in
     * registration order, the first to answer wins. Register during WxlModuleInit. 0 on success. */
    int  (*registerFileProvider)(WxlFileProviderFn fn, void* user);
    /* virtual paths: isVirtualKey answers 1 when any registered query does. Register during init. */
    int  (*registerVirtualKeyQuery)(WxlVirtualKeyFn fn, void* user);

    /* 1 when the client can open the name (archives, then loose files under Data\, then any module's virtual
     * files), 0 when it cannot. Opens and closes the file, reads nothing: use it to ask "is it there?" without
     * paying for the bytes. Quiet on a miss. */
    int  (*fileExists)(const char* name);

    /* ---- engine access, added for the equip module: check WXL_API_HAS(api, vpathBuildKey) once ---- */

    /* instances (see WxlModelInfo). 0 on success, a WXL_READ_* code otherwise (the struct is zeroed first). */
    int  (*modelInfo)(void* instance, WxlModelInfo* out);
    /* the bone table of the instance's loaded model; WXL_READ_NOT_PARSED (12) until the model is fully parsed */
    int  (*readBoneInfo)(void* instance, WxlBoneRead* io);
    /* the model file's path as the cache keys it; returns its length, 0 when unknown */
    size_t (*sharedPath)(void* shared, char* out, size_t cap);
    /* a loaded model's skin profile (opaque), NULL before it is attached; filterSkin keeps only the listed geosets'
     * triangles visible (the others are collapsed). */
    void*  (*sharedSkin)(void* shared);
    void   (*filterSkin)(void* skin, const uint16_t* geosetIds, uint32_t count);
    /* a character component's own instance, race and gender; 0 on success */
    int  (*cmoInfo)(void* cmo, WxlCmoInfo* out);

    /* model instances: get-or-create by path in a scene (the returned instance is one reference the caller must
     * release), attach to a parent at an attachment id (force bypasses the "point missing" exit), detach every child
     * of a parent at an attachment id, release one reference, bind a texture to the replaceable texture type 2, load a
     * texture by path (NULL on failure). A fault inside any of them is caught and logged; they then do nothing. */
    void*  (*createModel)(void* scene, const char* path);
    void   (*attachModel)(void* child, void* parent, uint32_t attachId, int force);
    void   (*detachSlot)(void* parent, uint32_t attachId);
    void   (*releaseModel)(void* instance);
    void   (*bindTexture)(void* instance, void* texture);
    void*  (*loadTexture)(const char* path);
    /* the child of `parent` attached at attachId whose model file has the same stem as `name`; NULL for none */
    void*  (*findAttachedChild)(void* parent, uint32_t attachId, const char* name);

    /* animation sequences. boneId 0xFFFFFFFF = the root/primary bone. */
    int      (*hasSequence)(void* instance, uint32_t sequenceId);
    uint32_t (*boneSequenceId)(void* instance, uint32_t boneId);
    void     (*setBoneSequence)(void* instance, uint32_t boneId, uint32_t sequenceId, uint32_t variation, uint32_t time,
                                float speed, int32_t blend, int32_t primary);
    /* the start anchor (ms) of bone 0's sequence; 0 before the bone block exists */
    int32_t  (*seqStartAnchor)(void* instance);

    /* bone palettes: copy palette rows from the pose source into the instance following collToChar (count entries,
     * 0xFF = leave the row alone). Refused (0) unless the instances still hold the models the table was built for. */
    int  (*copyRemappedBones)(void* dst, void* src, const uint8_t* collToChar, uint32_t count, const void* dstShared,
                              const void* srcShared);
    /* 1 when the engine rebuilt the instance's palette during this frame; *stamp receives the frame stamp */
    int  (*paletteBuiltThisFrame)(void* instance, uint32_t* stamp);
    /* mirrors the freshly built palette across the model's local Y axis; 1 when applied */
    int  (*mirrorPalette)(void* instance);

    /* records. itemDisplayInfo: 1 when the ItemDisplayInfo record exists. raceClientPrefix: 0 ok, 1 race id out of range
     * (*maxRaceId = the largest valid id), 2 no record, 3 record without a prefix. itemDataDisplayId reads the display id
     * out of an OnItemSlotChange item pointer (0 when unreadable). */
    int      (*itemDisplayInfo)(uint32_t displayId, WxlItemDisplayInfo* out);
    int      (*raceClientPrefix)(uint32_t raceId, char* out, size_t cap, int32_t* maxRaceId);
    uint32_t (*itemDataDisplayId)(const void* itemData);

    /* the client asks these when it attaches / draws a held item; one function each, a later call replaces the earlier */
    void (*setHandItemModelResolver)(WxlHandItemResolverFn fn);
    void (*setMirroredModelQuery)(WxlMirroredModelQueryFn fn);

    /* the virtual-path key the client would mint for a per-character model; returns the length, 0 on truncation */
    size_t (*vpathBuildKey)(char* out, size_t outSz, void* cmo, const char* realMdxPath, const uint16_t* geoIds,
                            uint32_t geoCount, const char* texPath, uint32_t variantKey, const char* materialPatchSpec);

    /* ---- engine access, added for the outline module: check WXL_API_HAS(api, outlineBatchState) once ---- */

    /* The units under the mouse and the locked target (in that order, deduplicated), for the reaction-colored outline.
     * Fills up to `max` entries and returns how many. `model` is an opaque instance handle (only compared, never
     * dereferenced); reaction is 0 hostile (hated / hostile), 1 neutral (unfriendly / neutral), 2 friendly and up;
     * isPlayer is 1 for a player character. */
    uint32_t (*outlineUnits)(WxlOutlineUnit* out, uint32_t max);
    /* The model instances of the creatures and objects the open quests still need (the quest log, the client's quest
     * cache and what is visible now), up to `max`, returned as the count. The scan is not cheap: call it on a timer. */
    uint32_t (*outlineQuestTargets)(const void** models, uint32_t max);
    /* 1 when the model batch about to be drawn may be stamped into an outline mask (an opaque or alpha-tested batch
     * that writes depth); 2 when it is a see-through batch (alpha-blended, additive, or drawn without a depth write)
     * that the caller may stamp if it chooses to; 0 when the engine has no device. *alphaRef receives the cutout
     * reference (0..1) the engine is using for it. */
    int (*outlineBatchState)(float* alphaRef);

    /* ---- unit state, added for the physics module: check WXL_API_HAS(api, instanceSwimming) once ---- */
    /* 1 when `instance`, or a model it is attached to (an item in a hand, a rider on a mount), belongs to a unit
       that is swimming: the client's own swim state, the one that picks the swim animations. 0 otherwise, also
       for an instance that is not a unit's. Cheap, thread-safe, never touches the map. */
    int (*instanceSwimming)(void* instance);
    /* ---- added after instanceSwimming: check WXL_API_HAS(api, instanceWaterDepth) once ---- */
    /* How deep in the water the swimming unit is that `instance` (or a model it is attached to) belongs to:
       (the liquid surface height - the unit's feet height) / the unit's collision height. The client starts a
       swim at 0.75 (feet 3/4 of a body below the surface: it swims with its head out of the water), the head is
       under at about 1.0, and a deep dive is above that. Returns -1 when the unit is not swimming or the
       instance is not a unit's. Cheap, thread-safe, never touches the map. */
    float (*instanceWaterDepth)(void* instance);
    /* ---- added for the outline module's quest turn-ins: check WXL_API_HAS(api, outlineQuestTurnIns) once ---- */
    /* The model instances of the visible creatures and objects that are waiting for the player to hand in a
       completed quest: the ones the server has marked with the "?" (the client's own quest giver status of the
       object, which the server sends for the quests of this player), up to `max`, returned as the count. Pointers
       only, never dereferenced by the caller. Cheaper than outlineQuestTargets (no quest cache), but call it on a
       timer all the same. */
    uint32_t (*outlineQuestTurnIns)(const void** models, uint32_t max);
    /* ---- added for the outline module's tracking outlines: check WXL_API_HAS(api, outlineTrackedTargets) once ---- */
    /* The visible creatures and objects the minimap is tracking for this player, exactly by the client's own rules
       for a minimap blip: a game object a tracking spell (Find Minerals, Find Herbs, Find Treasure, ...) or the
       tracking menu (mailboxes) shows, a creature a creature-type tracking spell or the server's tracking flag
       shows (not a player, not the player's own pet, not a dead one), and an NPC the tracking menu has picked
       (repair, vendors, trainers, innkeeper, ...). At most `max` entries, nearest limits aside: when maxYards is
       above 0 only the ones within that many yards of the player are listed. Pointers only, never dereferenced
       by the caller; call it on a timer. */
    uint32_t (*outlineTrackedTargets)(WxlOutlineTracked* out, uint32_t max, float maxYards);

    /* ---- engine access for the spell area module: check WXL_API_HAS(api, setSpellAreaRenderer) once ---- */
    /* The visible dynamic objects, up to `max`, returned as the count. Never dereferenced by the caller. */
    uint32_t (*spellAreaDynamicObjects)(WxlSpellAreaDynObject* out, uint32_t max);
    /* The visible units that are casting or channeling right now (and the active player when it is), up to `max`. */
    uint32_t (*spellAreaCasters)(WxlSpellAreaCaster* out, uint32_t max);
    /* The effects of a spell for the caster `casterGuid` (0 for none: no level, no modifiers). 1 when the spell exists. */
    int      (*spellAreaEffects)(uint32_t spellId, uint64_t casterGuid, WxlSpellAreaEffects* out);
    /* The targets of the cast of `spellId` that `casterGuid` has in progress. 1 when the client knows of one. */
    int      (*spellAreaPendingCast)(uint64_t casterGuid, uint32_t spellId, WxlSpellAreaPending* out);
    /* Where an object is: pos[3] and the facing in radians. 0 when it is not around. */
    int      (*spellAreaObjectPose)(uint64_t guid, float* pos, float* facing);
    /* A `size` x `size` texture from ARGB8888 pixels (copied: the caller keeps its buffer), bilinear filtered.
     * NULL on failure. The handle lives for the rest of the process. */
    void*    (*spellAreaCreateTexture)(const uint32_t* argbPixels, uint32_t size, const char* name);
    /* Draws one area. Only legal inside the render callback. */
    void     (*spellAreaDraw)(const WxlSpellAreaDraw* draw);
    /* The one function the world render calls (see WxlSpellAreaRenderFn); a later call replaces the earlier. */
    void     (*setSpellAreaRenderer)(WxlSpellAreaRenderFn fn, void* user);
    /* The spells that went off after `afterSequence` (0 for all that are kept), oldest first, up to `max`; returns the
     * count. The core keeps the last 64. Check WXL_API_HAS(api, spellAreaCastEvents) once. */
    uint32_t (*spellAreaCastEvents)(uint64_t afterSequence, WxlSpellAreaCastEvent* out, uint32_t max);
    /* The spells `spellId` triggers. 1 when it triggers any (and `out` says which), 0 otherwise. */
    int      (*spellAreaTriggers)(uint32_t spellId, WxlSpellAreaTriggers* out);
    /* The auras of the visible units whose spell casts another periodically, up to `max`, returned as the count.
     * Check WXL_API_HAS(api, spellAreaTriggerAuras) once. */
    uint32_t (*spellAreaTriggerAuras)(WxlSpellAreaAura* out, uint32_t max);
    /* ---- engine access for the spell visual extra module: check WXL_API_HAS(api, setSpellVisualTicker) once ---- */
    /* The SpellVisual.dbc ids of a spell (Spell.dbc SpellVisualID[0..1]); out2 receives both, 0 for none. Returns how many
     * are not 0. */
    uint32_t (*spellVisualIds)(uint32_t spellId, uint32_t* out2);
    /* 1 when SpellVisualKit.dbc has the row. */
    int      (*spellVisualKitExists)(uint32_t kitId);
    /* Plays a kit with the client's own code (see WxlSpellVisualPlay). 1 when the request was valid and the kit was handed to
     * the client, 0 when the spell, the kit or the object is not there. */
    int      (*spellVisualPlayKit)(const WxlSpellVisualPlay* play);
    /* Removes the effects of that kit and spell from the object's effect list. Returns how many were removed (0 when the
     * object is gone: its effects went with it). Only effects with that kit id and spell id are touched. */
    int      (*spellVisualClearKit)(uint64_t hostGuid, uint32_t spellId, uint32_t kitId);
    /* The spells that went off after `afterSequence` (0 for all that are kept), oldest first, up to `max`; returns the count. */
    uint32_t (*spellVisualGoEvents)(uint64_t afterSequence, WxlSpellVisualGoEvent* out, uint32_t max);
    /* The one tick the client calls (see WxlSpellVisualTickFn); a later call replaces the earlier, NULL removes it. */
    void     (*setSpellVisualTicker)(WxlSpellVisualTickFn fn, void* user);
    /* spellVisualClearKit with flags (WXL_SPELLVISUAL_CLEAR_*). With flags 0 it is spellVisualClearKit. Added after the first release
     * of the spell visual members: check WXL_API_HAS(api, spellVisualClearKitEx) and fall back to spellVisualClearKit. */
    int      (*spellVisualClearKitEx)(uint64_t hostGuid, uint32_t spellId, uint32_t kitId, uint32_t flags);
    /* Replaces the table of spell visuals that have a second projectile. When such a spell goes off the client launches its second
     * projectile as well (or instead, or by turns, per flags); a spell with no second visual, or whose visual is not in the table, goes
     * off as the client always did. count 0 empties the table. */
    void     (*spellVisualSetProjectiles)(const WxlSpellVisualProjectile* rows, uint32_t count);
    /* ---- ghost effects: check WXL_API_HAS(api, ghostShadersEnabled) once ---- */
    /* Replaces the library of effects (see WxlGhostEffect); count 0 empties it and ends every running effect. */
    void     (*ghostSetEffects)(const WxlGhostEffect* effects, uint32_t count);
    /* Puts an effect on a unit. `token` names the source (a kit state of the module), so the same source applying again replaces its own entry
     * and ghostRelease ends exactly it. durationMs 0 = until released. Several sources on one unit: the latest started shows as far as it has
     * faded in, the one before it shows in what is left, and the one before it returns when that ends (an ended one is kept until the
     * next has faded in, so a hand-over has no gap). 1 when the effect id is known. */
    int      (*ghostApply)(uint64_t unitGuid, uint32_t token, uint32_t effectId, uint32_t durationMs);
    /* Ends the entry of that source (it fades out over the effect's fadeMs). */
    void     (*ghostRelease)(uint64_t unitGuid, uint32_t token);
    /* The units that have an effect now, up to `max`, returned as the count. The renderer module's call. */
    uint32_t (*ghostStates)(WxlGhostState* out, uint32_t max);
    /* The visible units that carry an aura of any of the `spellCount` spells, up to `max`, returned as the count. With spells null and
     * spellCount 0 it reports every aura of every visible unit. */
    uint32_t (*ghostAuraHolders)(const uint32_t* spells, uint32_t spellCount, WxlGhostAuraHolder* out, uint32_t max);
    /* ParticleColor.dbc: color `level` (0 start, 1 middle, 2 end) of slot `slot` (0..2) of the row, as 0xAARRGGBB; 0 when the row is not there. */
    uint32_t (*ghostParticleColor)(uint32_t id, uint32_t slot, uint32_t level);
    /* The renderer module says it wants every batch of the models it draws named (OnM2BatchDrawPre / OnM2BatchDraw), in every render pass.
     * It sets it while some unit has an effect and clears it when none has, so the naming costs nothing the rest of the time. */
    void     (*ghostSetRendererActive)(int active);
    /* 1 when the client draws M2 models with its vertex shaders (the path the renderer module works with). */
    int      (*ghostShadersEnabled)(void);
    /* The lowest and highest z of a model instance's bounding box in model space (the height its ramp is measured over). 1 when known. */
    int      (*ghostModelBoundsZ)(void* instance, float* minZ, float* maxZ);
    /* Which texture units of the model batch being drawn are environment-mapped (read by the direction the surface faces, a sphere map): bit 0 = unit 0
     * (stage 0), bit 1 = unit 1 (stage 1); bit 4 = unit 0's texture matrix is the one of stage 1. Valid inside OnM2BatchDrawPre / OnM2BatchDraw, 0
     * otherwise. Check WXL_API_HAS(api, ghostBatchEnvUnits): a core without it has no environment textures to swap. */
    uint32_t (*ghostBatchEnvUnits)(void);

    /* ---- per-instance appearance, added for the equip module's direct render mode: check WXL_API_HAS(api, bindTextureType) ---- */

    /* Binds a texture (loadTexture's result) to every texture record of `instance` that declares replaceable `type` (2 = object skin,
     * 3 = weapon blade, ...). Like bindTexture, which is this with type 2. Only that instance changes, never the shared model. */
    void (*bindTextureType)(void* instance, uint32_t type, void* texture);
    /* Shows (visible 1) or hides (0) the skin sections of `instance` whose section id is in [first, last]. Only that instance changes,
     * never the shared skin (filterSkin does). Applied once the model has loaded when it has not yet. */
    void (*setGeosetVisible)(void* instance, uint32_t first, uint32_t last, int visible);
    /* 1 when the real model at `realMdxPath` is only right once WXLHelmOffsets.csv's offset/scale is written into a copy of it (the
     * baked virtual model); 0 when the real, shared file can be used as is. */
    int  (*vpathModelNeedsBake)(const char* realMdxPath);
} WxlApi;

#define WXL_API_HAS(api, member) \
    ((api) && (api)->structSize >= offsetof(WxlApi, member) + sizeof(((WxlApi*)0)->member))

/* ---- services the built-in modules offer ----------------------------------------------------- */

/* "weapon": the weapon module's answers to the equip extension, which decides what to attach to a hand. */
#define WXL_SERVICE_WEAPON "weapon"
/* What a held weapon needs when it is drawn directly ([Weapons] RenderMode=Direct): the REAL model, and its textures and geoset
 * filter to apply to the INSTANCE. modelPath is the sidecar's real path (a model the client can open as it is); materials is a
 * "<type>=<blp>|<type>=<blp>" spec (same format as the baked path's material patch spec, first row of a type wins); geoIds/geoCount
 * the sections to show (geoCount 0 = no filter); mirror 1 = an off-hand model that the render-time palette mirror must flip. */
typedef struct WxlWeaponDirectSpec
{
    char     modelPath[280];
    char     materials[2048];
    uint16_t geoIds[16];
    uint32_t geoCount;
    uint32_t mirror;
} WxlWeaponDirectSpec;

typedef struct WxlWeaponService
{
    uint32_t structSize;
    int (*getVirtualPath)(uint32_t displayId, uint32_t column, char* out, size_t outSz);
    int (*getOffhandVirtualPath)(uint32_t displayId, uint32_t column, char* out, size_t outSz, int* outAutoMirrored);
    int (*mirrorIsGeometric)(void);
    /* appended: 1 = out holds the direct-draw spec for (displayId, invSlot); 0 = this display stays on the baked path / stock */
    int (*getDirectSpec)(uint32_t displayId, uint32_t invSlot, WxlWeaponDirectSpec* out);
} WxlWeaponService;

/* ---- what a module exports -------------------------------------------------------------------- */

typedef struct WxlModuleInfo
{
    uint32_t structSize;           /* set by the core */
    char     name[32];             /* filled by the module: short name for the log */
    uint32_t versionMajor;
    uint32_t versionMinor;
} WxlModuleInfo;

/* Put this once in a module's source file. */
#define WXL_DEFINE_MODULE_ABI() \
    WXL_MODULE_API uint32_t WxlModuleAbiVersion(void) { return WXL_ABI_VERSION; }

typedef uint32_t (*WxlModuleAbiVersionFn)(void);
typedef int      (*WxlModuleInitFn)(const WxlApi* api, WxlModuleInfo* info);
typedef void     (*WxlModuleShutdownFn)(void);

#ifdef __cplusplus
}
#endif

#endif /* WXL_API_H */
