// wxl-equip-extension: equipment slot extension features for WarcraftXL.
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

#include "EquipExtension.hpp"
#include "EngineApi.hpp"
#include "WeaponService.hpp"
#include "wxl_module.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace wxl::scripts::equipextension
{
    namespace ev  = wxl::events;
    namespace eng = wxl::equip::eng;

    // The client's own built-in "missing texture" name: the texture loader special-cases it and hands back the
    // built-in checker with no file on disk (the same name CreateMaterial substitutes for an empty WMO texture slot).
    constexpr const char kFallbackTextureName[] = "createcrappygreentexture.blp";

    // ─── Sequence control (animation sync) ───────────────────────────────
    //
    // The injected build bound these three by address. In source they are CM2Model methods; the wrappers keep
    // the extension's call sites unchanged.
    static bool GM2_HasSequence(void* instance, uint32_t seqId)
    {
        return eng::HasSequence(instance, seqId);
    }

    static uint32_t GM2_GetBoneSequenceId(void* instance, uint32_t slot)
    {
        return eng::GetBoneSequenceId(instance, slot);
    }

    // The injected build's binding named the 5th argument "blendTime" and passed 0.0f. In the decomp it is the
    // sequence's playback SPEED (the client itself passes 1.0f there), and 0.0f would freeze the pose on its first
    // frame, so the call uses normal speed instead; the other arguments are passed exactly as before.
    static void GM2_SetBoneSequence(void* instance, uint32_t slot, uint32_t seqId,
                                     uint32_t prevSeqId, uint32_t prevSubSeqId,
                                     float /*blendTime: see above*/, uint32_t loop, uint32_t primary)
    {
        eng::SetBoneSequence(instance, slot, seqId, prevSeqId, prevSubSeqId, 1.0f,
                             static_cast<int32_t>(loop), static_cast<int32_t>(primary));
    }


    // ─── Data types ──────────────────────────────────────────────────────────────

    // List of skinSectionIds to show. count == 0 means "show all" (no filter applied).
    // WoW geoset IDs are two-part values (e.g. 1301 = group 13, option 01).
    struct GeosetFilter
    {
        uint16_t ids[16];
        uint32_t count;
    };

    // Maps collection bone index → character bone index (0xFF = unmatched).
    // Built by 3-pass matching: (1a) BoneNameCRC, (1b) key_bone_id raw scan, (1c) BoneIndicesByID LUT,
    //  then (2) parent-chain propagation.
    // Retail collection M2s (full-body chest pieces etc.) routinely have 60-100+ bones;
    // 48 was too small and caused the early-exit, leaving count=0 for all collection models.
    struct BoneRemap
    {
        uint16_t count;
        // true once a build ran against two FULLY PARSED models (even if it matched nothing). false for a default
        // or reset remap and for one that was attempted too early -- those must be retried, not treated as final.
        bool     resolved;
        uint8_t  collToChar[256];
        void*    collectionModel; // live M2 model this remap was built for (collection side)
        void*    characterModel;  // live M2 model this remap was built for (character/pose side)
        // How each collection bone was matched: 0 = unmatched, 1 = bone-name CRC, 2 = key bone id,
        // 3 = key-bone lookup table, 4 = inherited from its parent bone. Diagnostics only.
        uint8_t  how[256];
    };

    struct SidecarModelEntry
    {
        uint32_t modelSlot    = static_cast<uint32_t>(-1);
        uint32_t attachId     = static_cast<uint32_t>(-1);
        uint32_t modelFlags   = 0x2 | 0x4; // exact path unless the sidecar asks for race/gender suffixes
        uint32_t textureFlags = 0;
        char     folder[32]   = {};
        char     model[264]   = {};
        char     texture[264] = {};
        GeosetFilter geoFilter = {};
    };

    struct SidecarMaterialEntry
    {
        uint32_t modelIndex  = static_cast<uint32_t>(-1);
        uint32_t modelColumn = static_cast<uint32_t>(-1);
        uint32_t textureType = static_cast<uint32_t>(-1);
        char     folder[32]  = {};
        char     model[264]  = {};
        char     texture[264] = {};
        char     targetMode[32] = {}; // only "Hide" is consulted now, to skip a row entirely
    };

    // One attachment entry per attached M2. Keyed by CharModelObject pointer in g_attached.
    struct AttachEntry
    {
        uint32_t    equipSlot = static_cast<uint32_t>(-1); // internal model slot (0-10)
        uint32_t    attachId  = static_cast<uint32_t>(-1); // WoW attachment point id
        void*       subObj    = nullptr; // cmo->sceneNode stamped at last rebuild
        void*       renderCtx = nullptr; // live render context; null = evicted/dead
        char        keyBuf[264] = {};        // real M2 path (used for matching/dedup)
        char        mangledKeyBuf[264] = {}; // virtual _wxl_ path for GetRenderCtx (collection only)
        char        texBuf[264] = {};    // BLP path for BindTexSlot on re-attach
        char        matTexBuf[2048] = {}; // TextureType-keyed material texture patches for virtual M2 bytes
        GeosetFilter geoFilter  = {};
        BoneRemap    boneRemap  = {};
        uint32_t    mergeKey = 0; // non-zero keeps logical semicolon collection models separate
        uint32_t    displayId = 0; // ItemDisplayInfo id this entry was built from -- used to key
                                    // WXLEquipAnimations.csv's opt-in animation-sync lookup.
        bool        perFrameLogged    = false; // suppress repeated per-frame noise after first log
        bool        charSweepApplied = false; // set when character-model PerFrame sweep first copies bones
        bool        bbpLogDone       = false; // suppress OnBuildBonePalette remap dump after first fire
        bool        cloneBbpLogDone  = false; // suppress duplicate-ModelFrame fallback noise
        bool        suffixNotFound = false; // the model file is missing: [Equip] SuffixFallback=1 tried every suffix logic
            // and none names an existing .m2, or (direct mode) the real path does not exist. Phase1 then hands the engine the
            // (missing) raw path so it draws its own not-found model (the cube, Spells\ErrorCube.mdx), and Phase3 attaches that cube
            // WITHOUT texture bind, bone remap or geoset filter (those assume the real mesh's layout). See UsesBareCube.
        bool        direct = false; // [Equip] RenderMode=Direct: this entry uses the real, shared .m2 and gets its textures and
            // geoset visibility applied to the INSTANCE (ApplyDirectAppearance) instead of a baked virtual copy (VPathPopulate).
        bool        virtualPopulateFailed = false; // NeedsVirtualModel() was true but VPathPopulate
            // could not read the real backing file (mdx/skin read failure -- see VPathPopulate log).
            // Phase1 must NOT fall back to e.keyBuf (the raw, unpatched path) for these: that path was
            // already proven unreadable by the same failed populate call, the native GetRenderCtx can
            // still return a non-null placeholder/error-model context for it regardless, and feeding
            // that placeholder into BuildBoneRemap/geoset-filter code that assumes the real collection
            // mesh's layout is a memory-safety violation waiting to happen, not a cosmetic miss.
        uint16_t    texAnimProbeFrames = 0; // short targeted UV-animation diagnostic
        uint32_t    texAnimProbeFirst[4] = {};
        uint8_t     texAnimProbeChanged = 0;											

        // ─── Collection animation sync (character sequence → collection instance) ──────────
        // Not synced for TIMING/length -- only "the character started a (possibly new, possibly
        // re-looped) sequence" is tracked, then pushed once per change. See OnM2PerFrameUpdate.
        uint32_t    lastSyncedSeqId    = 0xFFFFFFFF; // sentinel: never yet compared
        int32_t     lastSyncedSeqStart = 0;          // character's RuntimeBone seqStart anchor (ms)
                                                      // last observed; a loop re-arm rewrites this
                                                      // even when seqId itself is unchanged, which
                                                      // is what catches a self-looping sequence
                                                      // (e.g. a long channel/cast) restarting.
        bool        seqSyncPrimed      = false;      // false until the first real anchor is read
    };

    // ─── File-scope state ─────────────────────────────────────────────────────────
    //
    // The weapon attachment scaffold (WeaponAttachEntry / g_weaponAttached) and the weapon
    // item-display/folder/vpath-override sidecar tables (g_sidecarItemDisplay, g_sidecarModelFolder,
    // WeaponVPathOverride / g_weaponVPaths) that used to live here are gone -- they existed solely
    // to feed EquipExtension's old runtime weapon model-swap path (LookupItemDisplayId,
    // PatchWeaponModelByDisplayId, OnWeaponVisualChange, OnItemDisplayLookup), all removed now that
    // WeaponExtension patches ItemModelData.dbc at the data level instead. See WeaponExtension.cpp.

static EquipExtension* g_equipInstance = nullptr; // set in the constructor, used by the raw hooks below

    // cmo (CharModelObject*) → attached M2 entries for that character
    static std::unordered_map<void*, std::vector<AttachEntry>> g_attached;

    // ─── Offhand weapon render-time auto-mirror tracking ───────────────────────────
    // See HandleOffhandWeaponOverride and ApplyOffhandAutoMirrorGuarded. renderCtx pointers here
    // are weapon instances currently attached at the offhand point whose model bytes are the
    // MAINHAND bake reused verbatim (WeaponGetOffhandVirtualPath's outAutoMirrored==true) -- they
    // need every bone in their own palette mirrored across local X at render time, every frame,
    // since OnBuildBonePalette re-derives the palette from scratch each time it fires.
    //
    // Keyed by subObj (the scene node the offhand weapon is attached under -- one per character/
    // preview instance) rather than a flat set, so re-equipping always cleanly forgets exactly the
    // two (column 0/1) renderCtx values this subObj had before, rather than leaking entries for
    // pointers that may since have been freed and reused by an unrelated instance -- see
    // HandleOffhandWeaponOverride's own update-in-place logic.
    struct OffhandMirrorState { void* rctx[2] = { nullptr, nullptr }; uint32_t lastStamp[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu }; };
    static std::unordered_map<void*, OffhandMirrorState> g_offhandMirrorBySubObj;
    // ApplyOffhandAutoMirrorGuarded itself is defined further down, after RenderCtxBoneCountGuarded/
    // GuardedReadPtr exist -- see the comment there for how it works.

    static bool g_sidecarLoaded = false;
    static std::unordered_map<uint32_t, std::vector<SidecarModelEntry>> g_sidecarModels;
    static std::unordered_map<uint32_t, std::vector<SidecarMaterialEntry>> g_sidecarMaterials;

    // Set to the cmo being processed in RebuildAllModels Phase1. OnM2SkinFinalize uses
    // this to apply the filter during a synchronous load that fires kFinalizeSkin inside
    // GetRenderCtx, before Phase1 has set entry.renderCtx.
    static void* g_currentRebuildCmo = nullptr;

    // ─── Slot config ──────────────────────────────────────────────────────────────

    struct SlotConfig
    {
        const char* folder;
        uint32_t    defAttach1;
        uint32_t    defAttach2;
        bool        defUseRace;
        bool        defUseGender;
    };

    // Indexed by internal model slot (0-13), matching sub_4f2640's first arg.
    //
    // Slots 11-13 (weapons) are new: unlike armor slots, the client already natively
    // attaches the weapon's own ModelName_1/2 at these attach points, so these entries
    // mainly matter for (a) sidecar-driven material patches on the native weapon model
    // and (b) any *additional* attached M2 the sidecar/DBC asks for. Default attach IDs
    // follow the classic ItemVisual convention: 1=HandRight (mainhand), 2=HandLeft
    // (offhand/shield), 3/4=ElbowRight/Left, dual-purposed as the ranged weapon + quiver
    // attach points. Verify against WXL_EQUIP_LOG output for your client build; the
    // upstream WarcraftXL core hook must also dispatch OnItemSlotChange/OnItemSlotClear
    // for these WoW equip slots (15/16/17) with a matching modelSlot value for any of
    // this to fire at all -- see the caveat in the PR/README notes.
    static const SlotConfig kSlotConfig[14] = {
        { "Head",     11,  55, true,  true  }, // 0  HEAD
        { "Shoulder",  6,   5, false, false }, // 1  SHOULDER (Model1=left/6, Model2=right/5)
        { "Shirt",    34,  34, false, false }, // 2  SHIRT
        { "Chest",    34,  34, false, false }, // 3  CHEST
        { "Waist",    53,  53, false, false }, // 4  WAIST
        { "Leg",       9,  10, false, false }, // 5  LEGS
        { "Foot",     47,  48, false, false }, // 6  FEET
        { "Bracer",    3,   4, false, false }, // 7  WRIST
        { "Glove",     1,   2, false, false }, // 8  HAND
        { "Cape",     12,  12, false, false }, // 9  BACK
        { "Tabard",   34,  34, false, false }, // 10 TABARD
        { "Weapon",    1,   1, false, false }, // 11 MAINHAND (HandRight_ItemVisual1)
        { "OffHand",    2,   2, false, false }, // 12 OFFHAND  (HandLeft_ItemVisual2, also shields)
        { "Ranged",    3,   4, false, false }, // 13 RANGED   (bow/gun=3, quiver/ammo=4)
    };
    constexpr uint32_t kCollectionAttach = 19;
    // Native attach-point ids for the other item kinds this extension's animation sync now also
    // covers (per WarcraftXL_equip.log's own Phase3 "attach=N" lines, cross-checked against each
    // slot's DBC attachA/attachB): shoulders attach at both 6 and 5 (a matched pair, one per side),
    // Waist/belt at 53, Head/helm at 11.
    constexpr uint32_t kShoulderAttachA = 6;
    constexpr uint32_t kShoulderAttachB = 5;
    constexpr uint32_t kWaistAttach     = 53;
    constexpr uint32_t kHeadAttach      = 11;
    constexpr uint32_t kFlagForceModelRaceGender = 0x80;

    // WoW C++ equip slot (0-18) → internal model slot. UINT32_MAX = not handled here.
    static const uint32_t kEquipToModelSlot[19] = {
        0,                       // 0  HEAD
        static_cast<uint32_t>(-1), // 1  NECK
        1,                       // 2  SHOULDER
        2,                       // 3  SHIRT
        3,                       // 4  CHEST
        4,                       // 5  WAIST
        5,                       // 6  LEGS
        6,                       // 7  FEET
        7,                       // 8  WRIST
        8,                       // 9  HAND
        static_cast<uint32_t>(-1), // 10 deferred (FINGER1)
        static_cast<uint32_t>(-1), // 11 deferred (FINGER2)
        static_cast<uint32_t>(-1), // 12 deferred (TRINKET1)
        static_cast<uint32_t>(-1), // 13 deferred (TRINKET2)
        9,                       // 14 BACK
        15,                      // 15 MAINHAND
        16,                      // 16 OFFHAND
        17,                      // 17 RANGED
        10,                      // 18 TABARD
    };

    // ─── Diagnostic call-order sequence (temporary -- weapon mainhand/offhand investigation) ─────
    // Shared by OnItemSlotChange/OnItemSlotClear and the diagnostic hooks below (ItemDisplayInfo-
    // LookupDetour, CharAddHandItemDetour) so their WarcraftXL_equip.log lines can be sorted back
    // into true call order even when GetTickCount()'s ~15ms resolution can't tell two calls apart.
    // InterlockedIncrement rather than a plain ++ since detours can in principle run off the main
    // thread (loader/streaming threads touch some of these paths) and this counter must never hand
    // out the same value twice. Remove alongside the diagnostic hooks once the investigation is
    // done -- a normal build has no use for this.
    static LONG g_diagSeq = 0;
    static uint32_t NextDiagSeq() noexcept { return static_cast<uint32_t>(InterlockedIncrement(&g_diagSeq)); }

    // ─── Debug logging ───────────────────────────────────────────────────────────

    static void EquipLog(const char* fmt, ...) noexcept
    {
        va_list ap; va_start(ap, fmt);
        wxl::LogCatV("EQUIP", fmt, ap);
        va_end(ap);
    }

    // ─── WXLEquipAnimations.csv: opt-in animation sync per item display id ─────────────
    //
    // Format: two columns, "ItemDisplayID,Animations" header expected (though the header row
    // isn't actually validated by name -- ANY line whose first field doesn't start with a digit
    // is treated as a header/comment and skipped, so the exact header text isn't load-bearing).
    // One data row per line after that: "<displayId>,<0 or 1>".
    // 1 = sync this display id's collection/shoulder/waist/head model to the character's current
    // sequence (see SyncCollectionSequence). 0 = explicitly never sync it. Any display id with NO
    // row at all defaults to 0 (never sync) -- this is opt-in, not opt-out, so shipping the DLL
    // with no CSV present changes nothing versus before this feature existed.
    static bool                          g_equipAnimCsvLoaded = false;
    static std::unordered_map<uint32_t, bool> g_equipAnimEnabled;

    static void LoadEquipAnimationsText(const std::string& text)
    {
        size_t pos = 0;
        uint32_t loaded = 0;
        while (pos < text.size())
        {
            const size_t nl = text.find_first_of("\r\n", pos);
            std::string line = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
            pos = (nl == std::string::npos) ? text.size() : nl + 1;
            if (line.empty()) continue;

            const size_t comma = line.find_first_of(",;"); // either separator
            if (comma == std::string::npos) continue;

            std::string idField  = line.substr(0, comma);
            std::string valField = line.substr(comma + 1);
            // tolerate a trailing comment/extra column and surrounding whitespace
            if (const size_t c2 = valField.find_first_of(",;"); c2 != std::string::npos) valField = valField.substr(0, c2);
            auto trim = [](std::string& s) {
                size_t a = s.find_first_not_of(" \t");
                size_t b = s.find_last_not_of(" \t");
                s = (a == std::string::npos) ? std::string() : s.substr(a, b - a + 1);
            };
            trim(idField);
            trim(valField);
            if (idField.empty() || valField.empty()) continue;
            // skip an optional header row ("displayId,enabled" or similar, non-numeric first field)
            if (!std::isdigit(static_cast<unsigned char>(idField[0]))) continue;

            char* end = nullptr;
            const unsigned long displayId = std::strtoul(idField.c_str(), &end, 10);
            if (end == idField.c_str()) continue;
            const bool enabled = (valField[0] == '1');

            g_equipAnimEnabled[static_cast<uint32_t>(displayId)] = enabled;
            ++loaded;
        }
        if (loaded) EquipLog("  WXLEquipAnimations loaded rows=%u", loaded);
    }

    static void LoadEquipAnimations()
    {
        if (g_equipAnimCsvLoaded) return;
        g_equipAnimCsvLoaded = true;

        std::vector<uint8_t> raw;
        bool haveCsv = false;
        if (FILE* f = std::fopen("WXL\\WXLEquipAnimations.csv", "rb"))   // <root>\WXL first, then the game files
        {
            uint8_t chunk[4096];
            size_t got;
            while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) raw.insert(raw.end(), chunk, chunk + got);
            std::fclose(f);
            haveCsv = !raw.empty();
        }
        if (!haveCsv && (!wxl::storage::ReadNative("DBFilesClient\\WXLEquipAnimations.csv", raw) || raw.empty()))
        {
            EquipLog("  WXLEquipAnimations: no CSV present, animation sync stays off for all items");
            return;
        }
        const std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());

        if (!text.empty()) LoadEquipAnimationsText(text);
        EquipLog("  WXLEquipAnimations ready rows=%zu", g_equipAnimEnabled.size());
    }

    // True only for a displayId with an explicit "1" row in WXLEquipAnimations.csv. Missing from
    // the table, a "0" row, or the CSV missing entirely all resolve to false -- opt-in by design.
    static bool IsAnimSyncEnabledForDisplayId(uint32_t displayId)
    {
        LoadEquipAnimations();
        const auto it = g_equipAnimEnabled.find(displayId);
        return it != g_equipAnimEnabled.end() && it->second;
    }

    static bool SameAttachModelGroup(const AttachEntry& a, const AttachEntry& b) noexcept
    {
        const bool aFiltered = a.geoFilter.count > 0;
        const bool bFiltered = b.geoFilter.count > 0;
        return a.mergeKey == b.mergeKey &&
               a.attachId == b.attachId &&
               aFiltered == bFiltered &&
               std::strcmp(a.keyBuf, b.keyBuf) == 0 &&
               std::strcmp(a.texBuf, b.texBuf) == 0 &&
               std::strcmp(a.matTexBuf, b.matTexBuf) == 0;
    }

    // ─── SEH helpers (no C++ objects — safe to use __try/__except) ───────────────

    static uint32_t GuardedReadU32(const void* ptr) noexcept
    {
        uint32_t v = 0;
        __try { v = *static_cast<const uint32_t*>(ptr); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return v;
    }

    static int32_t GuardedReadI32(const void* ptr) noexcept
    {
        int32_t v = 0;
        __try { v = *static_cast<const int32_t*>(ptr); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return v;
    }

    static void* GuardedReadPtr(const void* addr) noexcept
    {
        void* v = nullptr;
        __try { v = *static_cast<void* const*>(addr); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return v;
    }

    static void* NativeParentGuarded(void* instance) noexcept
    {
        if (!instance) return nullptr;
        void* parent = eng::ModelParent(instance);
        return parent != instance ? parent : nullptr;
    }

    // Locate the character instance inside a duplicated/parented M2 tree by shared-model identity.
    // We deliberately do not choose the absolute root: a character can itself be attached to a
    // mount or vehicle, while the collection mesh still needs the character's bone palette.
    static void* FindAncestorWithModelGuarded(void* instance, void* wantedModel) noexcept
    {
        if (!instance || !wantedModel) return nullptr;

        void* seen[32] = {};
        void* current = NativeParentGuarded(instance);
        for (uint32_t depth = 0; depth < 32; ++depth)
        {
            if (!current) return nullptr;
            for (uint32_t i = 0; i < depth; ++i)
                if (seen[i] == current) return nullptr;
            seen[depth] = current;

            if (eng::ModelShared(current) ==
                wantedModel)
                return current;
            current = NativeParentGuarded(current);
        }
        return nullptr;
    }

    static bool BoneRemapHasMatch(const BoneRemap& remap) noexcept
    {
        if (remap.count == 0 || remap.count > 65535) return false;
        for (uint32_t i = 0; i < remap.count; ++i)
            if (remap.collToChar[i] != 0xFF) return true;
        return false;
    }

    static bool BoneRemapMatchesContextsGuarded(const BoneRemap& remap,
                                                void* collectionCtx,
                                                void* characterCtx) noexcept
    {
        if (!BoneRemapHasMatch(remap) || !collectionCtx || !characterCtx ||
            collectionCtx == characterCtx || !remap.collectionModel || !remap.characterModel)
            return false;

        return eng::ModelShared(collectionCtx) ==
                   remap.collectionModel &&
               eng::ModelShared(characterCtx) ==
                   remap.characterModel;
    }

    /// Bones in the instance's loaded model, 0 when it is gone or not loaded (the core reads it under SEH).
    static uint32_t RenderCtxBoneCountGuarded(void* renderCtx) noexcept
    {
        return eng::ModelBoneCount(renderCtx);
    }

    static bool CopyRemappedBonesGuarded(uint8_t* dstBuf,
                                         uint32_t dstBoneCount,
                                         const uint8_t* srcBuf,
                                         uint32_t srcBoneCount,
                                         const BoneRemap& remap,
                                         void* dstRenderCtx,
                                         void* srcRenderCtx) noexcept
    {
        // The palette is allocated as modelBoneCount * 0x40 by the engine. A stale render-context
        // address can be recycled for a smaller model while g_attached still holds the old remap;
        // an unguarded copy loop would then write beyond that new palette and corrupt the heap.
        // The core does the copy (EquipHost.cpp CopyRemappedBones) and refuses unless the destination
        // model has the exact count the remap was built for and both instances still hold the models
        // the remap was built for. The palette pointers are opaque here: only checked for presence.
        if (!dstBuf || !srcBuf || dstBuf == srcBuf || !dstRenderCtx || !srcRenderCtx ||
            remap.count == 0 || remap.count > 65535 ||
            dstBoneCount == 0 || srcBoneCount == 0 ||
            remap.count != dstBoneCount || srcBoneCount > 65535 ||
            !remap.collectionModel || !remap.characterModel)
            return false;

        return eng::CopyRemappedBones(dstRenderCtx, srcRenderCtx, remap.collToChar, remap.count,
                                      remap.collectionModel, remap.characterModel);
    }

    // True if the engine rebuilt the palette during THIS frame. The OnBuildBonePalette event fires on EXIT of
    // CM2Model::AnimateMT, including its early-return paths (animation data not ready, or m_frameStamp already
    // equal to the scene frame stamp). On those paths the palette was NOT rebuilt, so mirroring again would
    // un-mirror (double flip) or touch a palette that was never filled. The check is made by the core.
    static bool PaletteBuiltThisFrameGuarded(void* renderCtx, uint32_t& stampOut) noexcept
    {
        return eng::PaletteBuiltThisFrame(renderCtx, stampOut);
    }

    // Mirrors the weapon across the model's local Y axis, bone by bone, on the freshly built palette. The matrix
    // math (a Q = W^-1 * S * W reflection per model, billboard bones reflected about their own pivot) is the
    // core's: EquipHost.cpp MirrorPalette. A stale renderCtx recycled for a smaller or unrelated model bails out
    // there (count 0) instead of writing past the live palette.
    static void ApplyOffhandAutoMirrorGuarded(void* renderCtx) noexcept
    {
        if (renderCtx) eng::MirrorPalette(renderCtx);
    }

    // SEH-only wrapper: no C++ objects in this function, __try is safe.
    // Catches access violations from garbage/dangling hash-table buckets — see RebuildAllModels.
    // owner28 = *(subObj + kOffSceneNodeOwner): the actual CharModelObject that owns the
    // M2 hash table — NOT the slot-dispatch 'cmo' from hkSlotDispatch, which is a different
    // (wrapper) object whose +4 hash-table pointer is always null.
    static void* SafeGetRenderCtx(void* owner28, const char* keyBuf) noexcept
    {
        void* result = nullptr;
        __try { result = eng::GetRenderCtx(owner28, keyBuf); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return result;
    }

    // SEH-only wrapper: no C++ objects in this function, __try is safe.
    // Mirrors SafeGetRenderCtx's rationale, but for DetachSlot: this is the first place in the whole
    // porting effort where a non-virtual entry's Phase1 key has been observed to exactly match
    // vanilla's own already-attached key (see the "hkSlotDispatch runs vanilla first" comment above
    // Phase1). If gm2::GetRenderCtx's refcount semantics for an already-resident model differ even
    // slightly under core 1.1 from what that get-ref-before-detach ordering assumes, our extra ref
    // from Phase1 would be illusory and this call would free the node down to zero, leaving the
    // dangling-pointer crash the original comment predicted for the opposite (wrong) ordering. This
    // wrapper can't fix that if it's a real refcount regression, but it stops a fault here from
    // taking the whole client down, and the log line pinpoints exactly which attachId faulted.
    static void SafeDetachSlot(void* subObj, uint32_t attachId) noexcept
    {
        __try { eng::DetachSlot(subObj, attachId); }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            EquipLog("  DetachSlot CRASH CAUGHT attachId=%u subObj=%p (see comment at SafeDetachSlot)",
                     attachId, subObj);
        }
    }

    // SEH-only wrappers: no C++ objects in these functions, __try is safe.
    // gm2::LoadResource and gm2::BindTexSlot had zero exception protection -- the crash trail so
    // far has ruled out GetRenderCtx and DetachSlot in turn (both already guarded, both now proven
    // clean via logging), and the client stops dead before the very first Phase3 log line, which is
    // printed *after* both of these calls. This is the next narrowest window to isolate.
    static void* SafeLoadResource(const char* texBuf, int flag) noexcept
    {
        void* result = nullptr;
        __try { result = eng::LoadResource(texBuf); (void)flag; }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            EquipLog("  LoadResource CRASH CAUGHT tex='%s'", texBuf ? texBuf : "(null)");
        }
        return result;
    }

    // Failsafe wrapper: if the requested texture fails to load (missing/corrupt .blp, whether from
    // a WXLEquipAnimations.csv/WXLHelmOffsets.csv-driven path or a plain DBC-resolved one), retries
    // once against the client's own built-in "missing texture" special-cased name
    // (kFallbackTextureName -- "createcrappygreentexture.blp", which
    // CreateMaterial already substitutes for an empty WMO texture_1 slot; the client's texture
    // loader recognizes it and hands back the built-in green/black checker with no real file on
    // disk needed). This bakes the model in visibly-broken-but-present form, matching how a real
    // missing texture already looks elsewhere in the client, instead of the item vanishing
    // entirely from Phase3's prior "skip attach" behavior. Returns null only if even the built-in
    // fallback name fails to resolve (should not happen; if it does, the caller's existing
    // skip-attach path is still the correct last resort).
    static void* SafeLoadResourceOrFallback(const char* texBuf, int flag, size_t phaseIdx,
                                             const char* logLabel) noexcept
    {
        void* tex = SafeLoadResource(texBuf, flag);
        if (tex) return tex;

        EquipLog("  %s[%zu] texture load failed '%s', retrying with built-in missing-texture fallback",
                 logLabel, phaseIdx, texBuf ? texBuf : "(null)");
        tex = SafeLoadResource(kFallbackTextureName, flag);
        if (tex)
            EquipLog("  %s[%zu] fallback texture bound in place of '%s'",
                     logLabel, phaseIdx, texBuf ? texBuf : "(null)");
        else
            EquipLog("  %s[%zu] built-in fallback texture ALSO failed to load, giving up",
                     logLabel, phaseIdx);
        return tex;
    }

    static bool SafeBindTexSlot(void* rctx, void* tex) noexcept
    {
        __try { eng::BindTexSlot(rctx, tex); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            EquipLog("  BindTexSlot CRASH CAUGHT rctx=0x%p tex=0x%p", rctx, tex);
            return false;
        }
    }


    // SEH wrapper for BuildBoneRemap's pointer walks.
    // BoneRemap is a POD struct (trivially destructible), so __try is safe inside this function.
    /// Summarizes how a collection model's bones were matched to the character's, and lists every bone with
    /// the data that decides matching (CRC, key id, parent). Logged for the first few remaps only: enough to
    /// see whether the CRC match is doing the work.
    static void LogBoneRemap(void* collRc, void* charRc, const BoneRemap& r) noexcept
    {
        if (r.count == 0 || !wxl::LogThrottle("equip.boneRemap", 24, 0)) return;
        uint32_t byHow[5] = {};
        uint32_t unmatched = 0;
        for (uint32_t i = 0; i < r.count && i < 256; ++i)
        {
            ++byHow[r.how[i] < 5 ? r.how[i] : 0];
            if (r.collToChar[i] == 0xFF) ++unmatched;
        }
        EquipLog("  BoneRemap: %u bones -> by CRC=%u, by key bone id=%u, by key lookup=%u, inherited from parent=%u, UNMATCHED=%u",
                 (uint32_t)r.count, byHow[1], byHow[2], byHow[3], byHow[4], unmatched);

        WxlBoneInfo bones[256] = {};
        WxlBoneRead read = {};
        read.structSize = sizeof(read);
        read.maxBones   = 256;
        read.bones      = bones;
        if (eng::ReadBones(collRc, read) != 0 || !read.bonesOk) return;
        const uint32_t collN = read.boneCount < 256 ? read.boneCount : 256;
        const WxlBoneInfo* cb = collN ? bones : nullptr;
        if (!cb) return;
        static const char* const kHow[5] = { "none", "crc", "key", "lookup", "parent" };
        for (uint32_t i = 0; i < collN; ++i)
        {
            const uint32_t to = r.collToChar[i];
            EquipLog("    bone %2u (crc=0x%08X keyId=%d parent=%d) -> char bone %s%u (%s)",
                     i, cb[i].nameCrc, cb[i].boneId, static_cast<int16_t>(cb[i].parent),
                     to == 0xFF ? "NONE " : "", to == 0xFF ? 0u : to,
                     kHow[r.how[i] < 5 ? r.how[i] : 0]);
        }
        (void)charRc;
    }

    /// [Equip] CsvOnly in WXLSetup.ini (default 0). 1 = what ItemDisplayInfo.dbc carries for extended equipment is ignored: its model names and
    /// textures (ModelName / ModelTexture, with the ":geoset" suffixes) and the attach points, flags and folder encoded in its Icon2 string. Only
    /// WXLItemDisplayModels.csv (and the material sidecar) extend a display: a display with no row there is left as the stock client draws it.
    static bool CsvOnly() noexcept
    {
        static const bool s_value = WxlIniGetBool("Equip", "CsvOnly", false);
        return s_value;
    }

    /// [Equip] SuffixFallback in WXLSetup.ini (default 0). 1 = when the model path built from the configured suffix logic
    /// does not name a file the client can open, the module tries the other suffix logics in turn (see
    /// BuildSlotPathWithSuffixFallback) and stops at the first path that exists. Applies to the sidecar CSV rows and to the
    /// DBC model lists alike.
    static bool SuffixFallback() noexcept
    {
        static const bool s_value = WxlIniGetBool("Equip", "SuffixFallback", false);
        return s_value;
    }

    /// [Equip] SuffixFallbackCube in WXLSetup.ini (default 1; only read when SuffixFallback=1). 1 = when every suffix logic
    /// failed, a model that needs the virtual-path bake is attached as the client's own not-found model (the cube) instead of
    /// being left out. 0 = leave the slot empty (the behaviour before SuffixFallback existed).
    static bool SuffixFallbackCube() noexcept
    {
        static const bool s_value = WxlIniGetBool("Equip", "SuffixFallbackCube", true);
        return s_value;
    }

    /// [Equip] RenderMode in WXLSetup.ini (default Baked). How an entry that needs more than one texture and/or a geoset filter is drawn:
    ///   Baked  = a virtual copy of the model is generated per character with the textures written into its texture table and the unused
    ///            geosets collapsed in its skin (VPathPopulate): the original behaviour.
    ///   Direct = the real .m2 is used as it is and the textures (ReplaceTexture per declared type) and the geosets (per-instance section
    ///            visibility) are set on the model INSTANCE, the way a plain one-texture item already works. No copy, no bake.
    /// Anything else (and 0 / 1) is read as Baked / Direct. A model that WXLHelmOffsets.csv offsets or scales stays Baked either way: the
    /// offset exists only in the baked bytes.
    static bool RenderModeDirect() noexcept
    {
        static const bool s_value = []() noexcept
        {
            char mode[32] = {};
            if (!WxlIniGetString("Equip", "RenderMode", mode, sizeof(mode)) || !mode[0]) return false;
            return _strnicmp(mode, "Direct", 6) == 0 || mode[0] == '1';
        }();
        return s_value;
    }

    /// [Bones] CrcPrimary in WXLSetup.ini (default 0). Read once, outside the SEH-guarded matcher.
    static bool CrcPrimaryBones() noexcept
    {
        static const bool s_value = WxlIniGetBool("Bones", "CrcPrimary", false);
        return s_value;
    }

    static BoneRemap BuildBoneRemapCore(void* collRc, void* charRc) noexcept
    {
        BoneRemap r = {};
        std::memset(r.collToChar, 0xFF, sizeof(r.collToChar));
        __try
        {
            // Live models of the two instances. A remap is only valid for the exact pair it was built for.
            WxlModelInfo collInfo, charInfo;
            if (!eng::Info(collRc, collInfo) || !eng::Info(charRc, charInfo)) return r;
            void* collM2 = collInfo.shared;
            void* charM2 = charInfo.shared;
            if (!collM2 || !charM2) return r;

            // The model file allocates its header up front and fills it from an async read; the self-relative
            // arrays are only usable once loading finished and the file was parsed (WxlModelInfo::parsed).
            // Until then the bone count can already look valid while the table points at unrelocated memory --
            // every bone then reads as the same garbage record and the remap gets built (and cached) from it.
            // Wait for both models; callers retry on !resolved.
            if (!collInfo.parsed || !charInfo.parsed)
            {
                if (wxl::LogThrottle("equip.boneRemap.notReady", 12, 500))
                    EquipLog("  BuildBoneRemap: deferred, model not fully parsed yet (coll=%d char=%d)",
                             collInfo.parsed ? 1 : 0, charInfo.parsed ? 1 : 0);
                return r;
            }
            r.collectionModel = collM2;
            r.characterModel  = charM2;
            r.resolved        = true;

            // The bone tables of the two models, read by the core. Up to 256 bones each (a char bone index must
            // fit in a byte below 0xFF) and the first 2048 entries of the key-bone lookup.
            WxlBoneInfo collBones[256] = {};
            WxlBoneInfo charBones[256] = {};
            uint16_t    charLutBuf[2048] = {};
            WxlBoneRead collRead = {};
            WxlBoneRead charRead = {};
            collRead.structSize = sizeof(collRead);
            collRead.maxBones   = 256;
            collRead.bones      = collBones;
            charRead.structSize = sizeof(charRead);
            charRead.maxBones   = 256;
            charRead.bones      = charBones;
            charRead.maxLookup  = 2048;
            charRead.lookup     = charLutBuf;
            if (eng::ReadBones(collRc, collRead) != 0 || eng::ReadBones(charRc, charRead) != 0) return r;

            // collToChar holds 256 entries, and a char bone index must fit in a byte below 0xFF.
            const uint32_t collN = collRead.boneCount < 256 ? collRead.boneCount : 256;
            const uint32_t charN = charRead.boneCount;
            const WxlBoneInfo* collBase = (collN && collRead.bonesOk) ? collBones : nullptr;
            const WxlBoneInfo* charBase = (charN && charRead.bonesOk) ? charBones : nullptr;

            const uint32_t  charLutN = charRead.lookupCount < 2048 ? charRead.lookupCount : 2048;
            const uint16_t* charLut  = (charRead.lookupCount && charRead.lookupOk) ? charLutBuf : nullptr;

            EquipLog("  BuildBoneRemap: collN=%u charN=%u collBase=%p charBase=%p charLut=%p",
                     collN, charN, static_cast<const void*>(collBase), static_cast<const void*>(charBase),
                     static_cast<const void*>(charLut));

            if (!collBase) return r;
            r.count = static_cast<uint16_t>(collN);

            // [Bones] CrcPrimary=1 in WXLSetup.ini makes the bone-name CRC match final: a CRC match is
            // never overwritten by the key-bone-id pass below. The default (0) keeps this module's own order,
            // in which the key-bone-id pass runs second and overwrites a CRC match for the same bone.
            const bool s_crcPrimary = CrcPrimaryBones();

            // Pass 1a: bone-name CRC.
            if (charBase)
            {
                for (uint32_t i = 0; i < collN; ++i)
                {
                    const uint32_t collCrc = collBase[i].nameCrc;
                    if (collCrc == 0) continue;
                    for (uint32_t j = 0; j < charN && j < 255; ++j)
                    {
                        if (charBase[j].nameCrc == collCrc) { r.collToChar[i] = static_cast<uint8_t>(j); r.how[i] = 1; break; }
                    }
                }
            }

            // Pass 1b: key_bone_id. Overwrites a CRC match for the same bone unless [Bones] CrcPrimary=1.
            if (charBase)
            {
                for (uint32_t i = 0; i < collN; ++i)
                {
                    if (s_crcPrimary && r.collToChar[i] != 0xFF) continue;
                    const int32_t key = collBase[i].boneId;
                    if (key < 0) continue;
                    for (uint32_t j = 0; j < charN && j < 255; ++j)
                    {
                        if (charBase[j].boneId == key)
                        {
                            r.collToChar[i] = static_cast<uint8_t>(j);
                            r.how[i] = 2; // (replaces a CRC match for this bone unless CrcPrimary)
                            break;
                        }
                    }
                }
            }

            // Pass 1c: BoneIndicesByID LUT for unmatched bones
            if (charLut)
            {
                for (uint32_t i = 0; i < collN; ++i)
                {
                    if (r.collToChar[i] != 0xFF) continue;
                    const int32_t key = collBase[i].boneId;
                    if (key < 0 || static_cast<uint32_t>(key) >= charLutN) continue;
                    const int16_t ci = static_cast<int16_t>(charLut[key]);
                    if (ci >= 0 && static_cast<uint32_t>(ci) < charN && ci < 255)
                    {
                        r.collToChar[i] = static_cast<uint8_t>(ci);
                        r.how[i] = 3;
                    }
                }
            }

            // Accessory chains in paper-doll collection models can be deeper than eight bones.
            for (uint32_t pass = 0; pass < collN; ++pass)
            {
                bool changed = false;
                for (uint32_t i = 0; i < collN; ++i)
                {
                    if (r.collToChar[i] != 0xFF) continue;
                    const int16_t parent = static_cast<int16_t>(collBase[i].parent);
                    if (parent < 0 || static_cast<uint32_t>(parent) >= collN) continue;
                    if (r.collToChar[parent] != 0xFF)
                    {
                        r.collToChar[i] = r.collToChar[parent];
                        r.how[i] = 4;
                        changed = true;
                    }
                }
                if (!changed) break;
            }

            // If no bone was matched at all, signal "not ready" by resetting count to 0 (the character M2 is
            // not parsed yet). count=0 makes every caller's retry guard re-fire until it is.
            {
                uint32_t matched = 0;
                for (uint32_t bi = 0; bi < r.count; ++bi)
                    if (r.collToChar[bi] != 0xFF) ++matched;
                if (matched == 0) r.count = 0;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return r;
    }

    static BoneRemap BuildBoneRemapGuarded(void* collRc, void* charRc) noexcept
    {
        const BoneRemap r = BuildBoneRemapCore(collRc, charRc);
        LogBoneRemap(collRc, charRc, r);
        return r;
    }


    // ─── Parse helpers ────────────────────────────────────────────────────────────

    // flags: 0x1=hide geoset, 0x2=no gender, 0x4=no race,
    //        0x8=append race to tex, 0x10=append gender to tex,
    //        0x20=model in subfolder, 0x40=new _Hu_F suffix,
    //        0x80=force model race/gender suffix

    static GeosetFilter ParseGeosetFilter(const char* spec)
    {
        GeosetFilter f = {};
        if (!spec || !*spec) return f;
        const char* p = spec;
        while (*p && f.count < 16)
        {
            uint32_t v = 0;
            while (*p >= '0' && *p <= '9') v = v * 10 + static_cast<uint32_t>(*p++ - '0');
            f.ids[f.count++] = static_cast<uint16_t>(v);
            if (*p == ',') p++;
            else break;
        }
        return f;
    }

    static bool CopyListPart(const char* list, uint32_t index, char* out, size_t outSz)
    {
        if (outSz == 0) return false;
        out[0] = '\0';
        if (!list) return false;

        const char* part = list;
        uint32_t cur = 0;
        for (;;)
        {
            const char* end = part;
            while (*end && *end != ';') ++end;

            if (cur == index)
            {
                while (part < end && (*part == ' ' || *part == '\t')) ++part;
                while (end > part && (end[-1] == ' ' || end[-1] == '\t')) --end;
                size_t len = static_cast<size_t>(end - part);
                if (len >= outSz) len = outSz - 1;
                if (len) std::memcpy(out, part, len);
                out[len] = '\0';
                return true;
            }

            if (!*end) break;
            part = end + 1;
            ++cur;
        }
        return false;
    }

    static void CopyString(char* out, size_t outSz, const char* value) noexcept
    {
        if (!out || outSz == 0) return;
        out[0] = '\0';
        if (!value) return;
        std::strncpy(out, value, outSz - 1);
        out[outSz - 1] = '\0';
    }

    static std::string TrimCopy(std::string value)
    {
        size_t first = 0;
        while (first < value.size() && (value[first] == ' ' || value[first] == '\t')) ++first;
        size_t last = value.size();
        while (last > first)
        {
            const char c = value[last - 1];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            --last;
        }
        return value.substr(first, last - first);
    }

    static std::string NormalizeCsvName(const std::string& value)
    {
        std::string out;
        out.reserve(value.size());
        for (char c : value)
        {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
        }
        return out;
    }

    // Field separator of a sidecar CSV, taken from its header line: ';' when the header has one (the column names never contain a
    // separator), otherwise ','. Decided per file, never per row: a geoset list such as 401,2301 keeps its commas in a ';' file.
    static char CsvDelimiterOf(const char* headerLine)
    {
        bool quoted = false;
        for (const char* p = headerLine; p && *p && *p != '\r' && *p != '\n'; ++p)
        {
            if (*p == '"') quoted = !quoted;
            else if (!quoted && *p == ';') return ';';
        }
        return ',';
    }

    static std::vector<std::string> ParseCsvLine(const char* line, char delim = ',')
    {
        std::vector<std::string> fields;
        std::string field;
        bool quoted = false;
        for (const char* p = line; *p; ++p)
        {
            char c = *p;
            if (c == '\r' || c == '\n')
            {
                if (!quoted) break;
            }
            if (quoted)
            {
                if (c == '"')
                {
                    if (p[1] == '"') { field.push_back('"'); ++p; }
                    else quoted = false;
                }
                else field.push_back(c);
            }
            else
            {
                if (c == '"') quoted = true;
                else if (c == delim) { fields.push_back(TrimCopy(field)); field.clear(); }
                else field.push_back(c);
            }
        }
        fields.push_back(TrimCopy(field));
        return fields;
    }

    static int FindCsvColumn(const std::vector<std::string>& header, const char* name)
    {
        const std::string wanted = NormalizeCsvName(name);
        for (size_t i = 0; i < header.size(); ++i)
            if (NormalizeCsvName(header[i]) == wanted)
                return static_cast<int>(i);
        return -1;
    }

    static const char* CsvField(const std::vector<std::string>& row, int column) noexcept
    {
        if (column < 0 || static_cast<size_t>(column) >= row.size()) return "";
        return row[static_cast<size_t>(column)].c_str();
    }

    static bool ParseU32(const char* text, uint32_t* out) noexcept
    {
        if (!text || !*text || !out) return false;
        char* end = nullptr;
        unsigned long value = std::strtoul(text, &end, 10);
        if (end == text) return false;
        *out = static_cast<uint32_t>(value);
        return true;
    }

    static bool StartsWithCI(const char* s, const char* prefix) noexcept;
    static bool ContainsCI(const char* s, const char* needle) noexcept;

    static uint32_t ParseModelColumn(const char* value) noexcept
    {
        if (!value || !*value) return static_cast<uint32_t>(-1);
        uint32_t numeric = 0;
        if (ParseU32(value, &numeric))
        {
            if (numeric == 0 || numeric == 1) return numeric;
            if (numeric == 2) return 1;
            return static_cast<uint32_t>(-1);
        }

        if (ContainsCI(value, "ModelName_1") || ContainsCI(value, "ModelTexture_1") ||
            ContainsCI(value, "Model_1") || ContainsCI(value, "Texture_1"))
            return 0;
        if (ContainsCI(value, "ModelName_2") || ContainsCI(value, "ModelTexture_2") ||
            ContainsCI(value, "Model_2") || ContainsCI(value, "Texture_2"))
            return 1;
        return static_cast<uint32_t>(-1);
    }

    static void NormalizedStemKey(const char* value, char* out, size_t outSz) noexcept
    {
        if (!out || outSz == 0) return;
        out[0] = '\0';
        if (!value) return;

        const char* base = value;
        for (const char* p = value; *p; ++p)
            if (*p == '\\' || *p == '/') base = p + 1;

        const char* end = base + std::strlen(base);
        for (const char* p = base; *p; ++p)
        {
            if (*p == ':' || *p == '.') { end = p; break; }
        }

        size_t n = 0;
        for (const char* p = base; p < end && n + 1 < outSz; ++p)
        {
            char c = *p;
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')
                out[n++] = c;
        }
        out[n] = '\0';
    }

    static bool ModelStemMatches(const char* sidecarModel, const char* model) noexcept
    {
        if (!sidecarModel || !*sidecarModel) return true;
        char a[264], b[264];
        NormalizedStemKey(sidecarModel, a, sizeof(a));
        NormalizedStemKey(model, b, sizeof(b));
        return a[0] && b[0] && std::strcmp(a, b) == 0;
    }

    static uint32_t ParseSidecarSlot(const char* slot) noexcept
    {
        if (!slot || !*slot) return static_cast<uint32_t>(-1);
        uint32_t numeric = 0;
        if (ParseU32(slot, &numeric) && numeric < 14) return numeric;

        if (StartsWithCI(slot, "Head")) return 0;
        if (StartsWithCI(slot, "Shoulder")) return 1;
        if (StartsWithCI(slot, "Shirt")) return 2;
        if (StartsWithCI(slot, "Chest") || StartsWithCI(slot, "Robe")) return 3;
        if (StartsWithCI(slot, "Waist") || StartsWithCI(slot, "Belt")) return 4;
        if (StartsWithCI(slot, "Leg") || StartsWithCI(slot, "Pant")) return 5;
        if (StartsWithCI(slot, "Foot") || StartsWithCI(slot, "Feet") || StartsWithCI(slot, "Boot")) return 6;
        if (StartsWithCI(slot, "Bracer") || StartsWithCI(slot, "Wrist")) return 7;
        if (StartsWithCI(slot, "Glove") || StartsWithCI(slot, "Hand")) return 8;
        if (StartsWithCI(slot, "Cape") || StartsWithCI(slot, "Back") || StartsWithCI(slot, "Cloak")) return 9;
        if (StartsWithCI(slot, "Tabard")) return 10;
        // Weapon slots. Bare "Weapon" is intentionally left unmapped (returns -1, i.e.
        // "any slot") since a display ID is normally only ever equipped in one weapon
        // slot anyway; use the specific names below when a display can appear in more
        // than one hand (e.g. a shield display that could be Offhand vs. Ranged).
        if (StartsWithCI(slot, "MainHand") || StartsWithCI(slot, "Main")) return 15;
        if (StartsWithCI(slot, "OffHand") || StartsWithCI(slot, "Off") || StartsWithCI(slot, "Shield")) return 16;
        if (StartsWithCI(slot, "Ranged") || StartsWithCI(slot, "Bow") || StartsWithCI(slot, "Gun")
            || StartsWithCI(slot, "Quiver") || StartsWithCI(slot, "Ammo")) return 17;
        return static_cast<uint32_t>(-1);
    }

    static uint32_t ModelFlagsForSuffixPolicy(const char* policy) noexcept
    {
        if (policy && (StartsWithCI(policy, "DBC") || StartsWithCI(policy, "Slot"))) return 0xffffffffu;
        if (!policy || !*policy || StartsWithCI(policy, "Exact")) return 0x2 | 0x4;
        if (StartsWithCI(policy, "None")) return 0x2 | 0x4;
        if (StartsWithCI(policy, "Retail")) return 0x40;
        if (StartsWithCI(policy, "New")) return 0x40;
        if (StartsWithCI(policy, "Legacy")) return 0;
        if (StartsWithCI(policy, "Race")) return 0;
        return 0x2 | 0x4;
    }

    static uint32_t TextureFlagsForPolicy(const char* policy) noexcept
    {
        if (policy && (StartsWithCI(policy, "DBC") || StartsWithCI(policy, "Slot"))) return 0xffffffffu;
        if (!policy || !*policy || StartsWithCI(policy, "Exact")) return 0;
        if (StartsWithCI(policy, "None")) return 0;
        if (StartsWithCI(policy, "Retail")) return 0x8 | 0x10 | 0x40;
        if (StartsWithCI(policy, "New")) return 0x8 | 0x10 | 0x40;
        if (StartsWithCI(policy, "Legacy")) return 0x8 | 0x10;
        if (StartsWithCI(policy, "Race")) return 0x8 | 0x10;
        return 0;
    }

    static void ParseAttachField(const char* start, const char* end,
                                  uint32_t* leftOut, uint32_t* rightOut)
    {
        uint32_t a = 0;
        const char* p = start;
        while (p < end && *p >= '0' && *p <= '9') a = a * 10 + static_cast<uint32_t>(*p++ - '0');
        *leftOut = a;
        if (p < end && *p == '|')
        {
            p++;
            uint32_t b = 0;
            while (p < end && *p >= '0' && *p <= '9') b = b * 10 + static_cast<uint32_t>(*p++ - '0');
            *rightOut = b;
        }
        else { *rightOut = a; }
    }

    // Icon2 format: "<attach1>:<attach2>:<flags>:<customfolder>" — each field optional.
    // Caller sets attach/flag defaults; only fields present in the string override them.
    // Guard: only call when icon2str starts with ':' or a digit.
    static void ParseIcon2(const char* icon2str,
                            uint32_t* attachA_l, uint32_t* attachA_r,
                            uint32_t* attachB_l, uint32_t* attachB_r,
                            uint32_t* flags,
                            char* customFolder, size_t customFolderSz)
    {
        *flags = 0;
        if (customFolder) customFolder[0] = '\0';
        if (!icon2str || !*icon2str) return;

        const char* f2 = icon2str;
        while (*f2 && *f2 != ':') f2++;
        if (icon2str != f2) ParseAttachField(icon2str, f2, attachA_l, attachA_r);
        if (*f2 != ':') return;

        const char* f3 = f2 + 1;
        while (*f3 && *f3 != ':') f3++;
        if (f2 + 1 != f3) ParseAttachField(f2 + 1, f3, attachB_l, attachB_r);
        if (*f3 != ':') return;

        const char* f4 = f3 + 1;
        while (*f4 && *f4 != ':') f4++;
        if (f3 + 1 != f4)
        {
            uint32_t v = 0;
            for (const char* p = f3 + 1; p < f4; p++) v = v * 10 + static_cast<uint32_t>(*p - '0');
            *flags = v;
        }
        if (*f4 != ':') return;

        if (customFolder && customFolderSz > 1)
        {
            size_t len = std::strlen(f4 + 1);
            if (len >= customFolderSz) len = customFolderSz - 1;
            std::memcpy(customFolder, f4 + 1, len);
            customFolder[len] = '\0';
        }
    }

    static bool Icon2FieldHasValue(const char* icon2str, uint32_t fieldIndex)
    {
        if (!icon2str) return false;
        const char* start = icon2str;
        for (uint32_t i = 0; i < fieldIndex; ++i)
        {
            while (*start && *start != ':') ++start;
            if (*start != ':') return false;
            ++start;
        }
        const char* end = start;
        while (*end && *end != ':') ++end;
        return end > start;
    }

    static bool StartsWithCI(const char* s, const char* prefix) noexcept
    {
        if (!s || !prefix) return false;
        while (*prefix)
        {
            char a = *s++;
            char b = *prefix++;
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) return false;
        }
        return true;
    }

    static bool ContainsCI(const char* s, const char* needle) noexcept
    {
        if (!s || !needle || !*needle) return false;
        for (const char* p = s; *p; ++p)
        {
            const char* a = p;
            const char* b = needle;
            while (*a && *b)
            {
                char ca = *a++;
                char cb = *b++;
                if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
                if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
                if (ca != cb) break;
            }
            if (!*b) return true;
        }
        return false;
    }

    static bool IsKnownObjectComponentFolder(const char* folder, size_t len) noexcept
    {
        static const char* kFolders[] = {
            "Head", "Shoulder", "Shirt", "Chest", "Waist", "Leg", "Foot",
            "Bracer", "Glove", "Cape", "Tabard", "Collections", "Weapon",
        };

        for (const char* known : kFolders)
        {
            size_t knownLen = std::strlen(known);
            if (knownLen != len) continue;

            bool match = true;
            for (size_t i = 0; i < len; ++i)
            {
                char a = folder[i];
                char b = known[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a != b)
                {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        return false;
    }

    static const char* InferObjectComponentFolder(const char* name, bool isCollection,
                                                  const char* customFolder,
                                                  const char* slotFolder) noexcept
    {
        if (customFolder && *customFolder) return customFolder;
        if (isCollection) return "Collections";
        // Do NOT infer the folder from a "collections_" (or similar) filename prefix: the
        // sidecar CSV (WXLItemDisplayModels.csv) proves that prefix is just a naming
        // convention for the model's *set*, not its on-disk folder -- e.g. displayId=71052's
        // "collections_leather_raiddruiddragon_d_01_shoulder_l.mdx" carries the "collections_"
        // prefix but its authoritative Folder column says "Shoulder", not "Collections". The
        // sidecar path (addSidecarModels) already passes that column through as customFolder,
        // which is handled above; this fallback only ever applies to non-sidecar DBC-only rows,
        // where slotFolder (the slot's own default) is the correct answer, not a name guess.
        if (StartsWithCI(name, "lshoulder_") || StartsWithCI(name, "rshoulder_") ||
            StartsWithCI(name, "shoulder_") || ContainsCI(name, "_shoulder_l") ||
            ContainsCI(name, "_shoulder_r"))
            return "Shoulder";
        if (StartsWithCI(name, "cape_")) return "Cape";
        if (StartsWithCI(name, "tabard_")) return "Tabard";
        return slotFolder;
    }

    static uint32_t InferObjectComponentAttach(const char* name, bool isCollection,
                                               bool explicitAttach,
                                               uint32_t attach) noexcept
    {
        if (explicitAttach || isCollection) return attach;
        if (ContainsCI(name, "lshoulder_") || ContainsCI(name, "_shoulder_l")) return 6;
        if (ContainsCI(name, "rshoulder_") || ContainsCI(name, "_shoulder_r")) return 5;
        // Custom shoulder models often aren't named with a "_shoulder_l"/"_shoulder_r" infix at
        // all -- just a bare "_l"/"_r" side suffix right before the extension (e.g.
        // "leather_raiddruidt2_d_01_shoulder_l.mdx" already matches above via the infix check,
        // but simpler stems like "myitem_shoulder_left_r.mdx" or "custom_pad_l.mdx" only carry
        // the suffix). Only applied to names that look shoulder-related to avoid false positives
        // on unrelated "_l"/"_r"-suffixed models from other slots.
        if (ContainsCI(name, "shoulder"))
        {
            if (ContainsCI(name, "_l.") || ContainsCI(name, "_l_")) return 6;
            if (ContainsCI(name, "_r.") || ContainsCI(name, "_r_")) return 5;
        }
        if (ContainsCI(name, "collections_"))
        {
            if (ContainsCI(name, "_shoulder_l")) return 6;
            if (ContainsCI(name, "_shoulder_r")) return 5;
            if (ContainsCI(name, "collections_belt_") || ContainsCI(name, "_belt")) return 53;
        }
        if (ContainsCI(name, "cape_")) return 12;
        if (ContainsCI(name, "tabard_")) return 34;
        return attach;
    }

    static bool SlotAllowsNormalObjectModel(uint32_t modelSlot) noexcept
    {
        switch (modelSlot)
        {
            case 0:  // Head
            case 1:  // Shoulder
            case 4:  // Waist / 3D belts
            case 9:  // Back/cape
            case 10: // Tabard
            case 15: // MainHand
            case 16: // OffHand
            case 17: // Ranged
                return true;
            default:
                return false;
        }
    }

    static bool IsCollectionObjectPath(const char* path) noexcept
    {
        return ContainsCI(path, "objectcomponents\\collections\\") ||
               ContainsCI(path, "objectcomponents/collections/");
    }

    static bool IsCollectionGloveBodyModel(uint32_t modelSlot, const char* stem) noexcept
    {
        return modelSlot == 8 && stem && ContainsCI(stem, "_glove");
    }

    static bool NeedsVirtualModel(const AttachEntry& e) noexcept
    {
        return e.matTexBuf[0] ||
               e.geoFilter.count > 0 ||
               (e.texBuf[0] && IsCollectionObjectPath(e.keyBuf));
    }

    // Reads bone 0's RuntimeBone::seqStart anchor off a character instance's bone-state block.
    // Bone 0 is what GetBoneSequenceId(-1)/SetBoneSequence(-1, ...) resolve to directly (the "-1
    // shortcuts straight to bone index 0" primary-slot shortcut) -- so this is the same bone whose
    // assigned/pending sequence GetBoneSequenceId(-1) already reports, just reaching the ANCHOR
    // field instead. The anchor is rewritten by the engine every time it (re-)arms a sequence on
    // that bone, including a self-loop restart where the seqId itself never changes -- which is
    // exactly the signal a plain GetBoneSequenceId poll would miss for a long channel/cast loop.
    static int32_t GuardedReadCharSeqStartAnchor(void* charInstance) noexcept
    {
        // Bone 0's current sequence start (CM2Model::m_bones[0].m_sequence.m_startTime).
        __try { return eng::SeqStartAnchor(charInstance); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    // Pushes the character's currently-assigned primary sequence onto an animation-sync-eligible
    // entry's own render context (Collections overlays, plus shoulder/waist/head accessories -- see
    // IsAnimSyncEligible), gated by HasSequence so a model whose own animation set doesn't carry
    // that id is left alone rather than silently falling back to whatever kResolveSequenceFallback
    // substitutes. Fires once per detected change (new seqId OR the character's own seqStart anchor
    // moving, which also covers a same-id self-loop restart); deliberately does NOT attempt to
    // match playback position/length between the two models.
    static void SyncCollectionSequence(AttachEntry& entry, void* charInstance) noexcept
    {
        const uint32_t charSeq   = GM2_GetBoneSequenceId(charInstance, static_cast<uint32_t>(-1));
        const int32_t  seqStart  = GuardedReadCharSeqStartAnchor(charInstance);

        if (entry.seqSyncPrimed &&
            charSeq == entry.lastSyncedSeqId &&
            seqStart == entry.lastSyncedSeqStart)
        {
            return; // nothing changed, including no loop restart
        }

        entry.lastSyncedSeqId    = charSeq;
        entry.lastSyncedSeqStart = seqStart;
        entry.seqSyncPrimed      = true;

        if (!GM2_HasSequence(entry.renderCtx, charSeq))
        {
            EquipLog("  SeqSync: rctx=0x%p seqId=%u NOT present on collection model, skip push",
                     entry.renderCtx, charSeq);
            return;
        }

        GM2_SetBoneSequence(entry.renderCtx, static_cast<uint32_t>(-1), charSeq,
                             /*prevSeqId*/ 0, /*prevSubSeqId*/ 0,
                             /*blendTime*/ 0.0f, /*loop*/ 1, /*primary*/ 1);
        EquipLog("  SeqSync: rctx=0x%p seqId=%u pushed (seqStart=%d)",
                 entry.renderCtx, charSeq, seqStart);
    }

    static bool IsCollectionEntry(const AttachEntry& e) noexcept
    {
        return e.geoFilter.count > 0 || IsCollectionObjectPath(e.keyBuf);
    }

    static bool IsRootSkinnedEntry(const AttachEntry& e) noexcept
    {
        // Retail ModelType=1 cape M2s are full character-space skinned models. The DB2
        // builder marks them with the synthetic root attachment even though their path is
        // under ObjectComponents\Cape rather than ObjectComponents\Collections.
        return e.attachId == kCollectionAttach &&
               (IsCollectionEntry(e) || e.equipSlot == 10);
    }

    // True when this entry shows the engine's not-found model bare (no texture bind, bone remap or geoset filter):
    //  - a baked entry whose every suffix logic failed (SuffixFallback + SuffixFallbackCube, see Phase1), or
    //  - a direct entry whose real path does not exist (there is no bake that could fail, the path simply is not there).
    static bool UsesBareCube(const AttachEntry& e) noexcept
    {
        if (!e.suffixNotFound) return false;
        if (e.direct) return true;
        return e.virtualPopulateFailed && SuffixFallback() && SuffixFallbackCube();
    }

    static bool NeedsManualBoneRemap(const AttachEntry& e) noexcept
    {
        // Full-body collection overlays are attached to the character root and need their
        // palette driven from the character skeleton. Dedicated helm/shoulder/belt models use
        // native attachment points and must retain their own accessory-bone animation chains.
        return IsRootSkinnedEntry(e);
    }

    static bool IsAnimSyncEligible(const AttachEntry& e) noexcept
    {
        // Collections/root-skinned overlays (own animation tracks merged onto the body) PLUS the
        // native-attach-point accessories called out for this feature: shoulders, waist/belt,
        // head/helm. Each of these rides its OWN separate M2 instance with its own animation set
        // (unlike Collections, they are NOT bone-remapped onto the character skeleton -- see
        // NeedsManualBoneRemap above), so "follow the character's sequence" here means pushing the
        // same seqId onto that separate instance, not copying bone matrices.
        //
        // Deliberately excludes weapons (kWeaponAttachOffHand and the mainhand path): those already
        // have their own sheathe/held-pose handling in WeaponExtension.cpp and are out of scope for
        // this sync.
        //
        // Shape eligibility alone is NOT enough, though -- WXLEquipAnimations.csv gates the actual
        // per-displayId opt-in below. A displayId with no "1" row in that CSV (including simply
        // having no row at all, which is the default with no CSV shipped) returns false here even
        // if it's otherwise a Collections/shoulder/waist/head entry. This was added after enabling
        // the sync unconditionally for every eligible entry turned out to cause a regression on
        // some content; opt-in per item keeps it scoped to models actually verified to want it.
        bool shapeEligible = false;
        if (IsRootSkinnedEntry(e)) shapeEligible = true;
        else switch (e.attachId)
        {
            case kShoulderAttachA:
            case kShoulderAttachB:
            case kWaistAttach:
            case kHeadAttach:
                shapeEligible = true;
                break;
            default:
                break;
        }
        if (!shapeEligible) return false;
        return IsAnimSyncEnabledForDisplayId(e.displayId);
    }

    static bool ShouldDetachDefaultAttachPoints(const AttachEntry& e) noexcept
    {
        if (e.equipSlot >= 11) return false;
        if (e.equipSlot == 8 && e.attachId == kCollectionAttach) return false;
        return true;
    }

    static void AnalyzeModelList(const char* list, bool* hasCollection, bool* hasNormal)
    {
        char part[264] = {};
        for (uint32_t idx = 0; idx < 16; ++idx)
        {
            if (!CopyListPart(list, idx, part, sizeof(part))) break;
            if (!part[0]) continue;
            if (std::strchr(part, ':')) *hasCollection = true;
            else                        *hasNormal = true;
        }
    }

    static bool ReadSidecarLines(const char* path, std::vector<std::string>& lines)
    {
        lines.clear();
        if (!path || !*path) return false;

        if (FILE* f = std::fopen(path, "rb"))
        {
            char line[4096];
            while (std::fgets(line, sizeof(line), f))
                lines.emplace_back(line);
            std::fclose(f);
            EquipLog("sidecar '%s': found on disk (%zu lines)", path, lines.size());
            return !lines.empty();
        }

        std::vector<uint8_t> raw;
        if (!wxl::storage::ReadNative(path, raw) || raw.empty())
        {
            EquipLog("sidecar '%s': NOT FOUND (not on disk relative to working dir '%s', not in game archives)",
                     path, wxl::WorkingDirectory());
            return false;
        }
        std::string bytes(reinterpret_cast<const char*>(raw.data()), raw.size());
        const bool ok = true;
        if (!ok) return false;

        size_t start = 0;
        for (size_t i = 0; i <= bytes.size(); ++i)
        {
            if (i != bytes.size() && bytes[i] != '\n') continue;
            std::string line = bytes.substr(start, i - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
            start = i + 1;
        }
        EquipLog("sidecar '%s': found in game archives (%zu lines)", path, lines.size());
        return !lines.empty();
    }

    static void LoadSidecarFile(const char* path)
    {
        std::vector<std::string> lines;
        if (!ReadSidecarLines(path, lines)) return;

        const char delim = CsvDelimiterOf(lines[0].c_str()); // ',' or ';', by the header line
        const std::vector<std::string> header = ParseCsvLine(lines[0].c_str(), delim);
        {
            std::string headerText = lines[0];
            while (!headerText.empty() && (headerText.back() == '\r' || headerText.back() == '\n')) headerText.pop_back();
            EquipLog("sidecar '%s' header: %s", path, headerText.c_str());
        }
        const int cDisplay = FindCsvColumn(header, "DisplayID");
        const int cSlot = FindCsvColumn(header, "Slot");
        int cModel = FindCsvColumn(header, "Model");
        if (cModel < 0) cModel = FindCsvColumn(header, "ModelStem");
        if (cModel < 0) cModel = FindCsvColumn(header, "ModelName");
        int cTexture = FindCsvColumn(header, "Texture");
        if (cTexture < 0) cTexture = FindCsvColumn(header, "TextureStem");
        if (cTexture < 0) cTexture = FindCsvColumn(header, "ModelTexture");
        const int cFolder = FindCsvColumn(header, "Folder");
        const int cGeosets = FindCsvColumn(header, "Geosets");
        const int cAttach = FindCsvColumn(header, "Attach");
        const int cSuffixPolicy = FindCsvColumn(header, "SuffixPolicy");
        const int cTexturePolicy = FindCsvColumn(header, "TexturePolicy");
        const int cFlags = FindCsvColumn(header, "Flags");

        if (cDisplay < 0 || cModel < 0)
        {
            EquipLog("sidecar '%s': missing DisplayID or Model column", path);
            return;
        }

        uint32_t loaded = 0;
        for (size_t lineIndex = 1; lineIndex < lines.size(); ++lineIndex)
        {
            if (lines[lineIndex].empty()) continue;
            const std::vector<std::string> row = ParseCsvLine(lines[lineIndex].c_str(), delim);
            uint32_t displayId = 0;
            if (!ParseU32(CsvField(row, cDisplay), &displayId) || displayId == 0) continue;

            SidecarModelEntry e = {};
            e.modelSlot = ParseSidecarSlot(CsvField(row, cSlot));
            e.modelFlags = ModelFlagsForSuffixPolicy(CsvField(row, cSuffixPolicy));
            e.textureFlags = TextureFlagsForPolicy(CsvField(row, cTexturePolicy));

            uint32_t attach = static_cast<uint32_t>(-1);
            if (ParseU32(CsvField(row, cAttach), &attach)) e.attachId = attach;

            uint32_t extraFlags = 0;
            if (ParseU32(CsvField(row, cFlags), &extraFlags)) e.modelFlags |= extraFlags;

            CopyString(e.folder, sizeof(e.folder), CsvField(row, cFolder));
            CopyString(e.model, sizeof(e.model), CsvField(row, cModel));
            CopyString(e.texture, sizeof(e.texture), CsvField(row, cTexture));

            char* colon = std::strchr(e.model, ':');
            if (colon)
            {
                *colon = '\0';
                e.geoFilter = ParseGeosetFilter(colon + 1);
            }
            const char* geosets = CsvField(row, cGeosets);
            if (geosets && *geosets) e.geoFilter = ParseGeosetFilter(geosets);
            if (!e.model[0]) continue;

            g_sidecarModels[displayId].push_back(e);
            ++loaded;
        }

        EquipLog("sidecar '%s': data rows=%zu loaded=%u skipped=%zu%s", path, lines.size() - 1, loaded,
            lines.size() - 1 - loaded,
            loaded ? "" : "   <-- NOTHING LOADED: check the header column names and the row values");
    }

    static void LoadMaterialSidecarFile(const char* path)
    {
        std::vector<std::string> lines;
        if (!ReadSidecarLines(path, lines)) return;

        const char delim = CsvDelimiterOf(lines[0].c_str()); // ',' or ';', by the header line
        const std::vector<std::string> header = ParseCsvLine(lines[0].c_str(), delim);
        {
            std::string headerText = lines[0];
            while (!headerText.empty() && (headerText.back() == '\r' || headerText.back() == '\n')) headerText.pop_back();
            EquipLog("sidecar '%s' header: %s", path, headerText.c_str());
        }
        const int cDisplay = FindCsvColumn(header, "DisplayID");
        const int cModelIndex = FindCsvColumn(header, "ModelIndex");
        const int cModelColumn = FindCsvColumn(header, "ModelColumn");
        const int cModel = FindCsvColumn(header, "Model");
        const int cTextureType = FindCsvColumn(header, "TextureType");
        const int cFolder = FindCsvColumn(header, "Folder");
        const int cTexture = FindCsvColumn(header, "Texture");
        const int cTargetMode = FindCsvColumn(header, "TargetMode");
        // NOTE: Layer, SkinSectionIDs, BatchIndexes, TargetSkinSectionIDs, and TargetBatchIndexes
        // are intentionally not looked up here -- texture-value patching is TextureType-keyed only
        // (see PatchTargetedMaterialTextures in VirtualPath.cpp), and the hide-by-batch machinery
        // those columns used to feed has been removed along with them. MaterialResourcesID and
        // FileDataID were never read by this loader either; all seven of those columns can be
        // dropped from the CSV entirely.

        if (cDisplay < 0 || cTexture < 0)
        {
            EquipLog("material sidecar '%s': missing DisplayID or Texture column", path);
            return;
        }

        uint32_t loaded = 0;
        for (size_t lineIndex = 1; lineIndex < lines.size(); ++lineIndex)
        {
            if (lines[lineIndex].empty()) continue;
            const std::vector<std::string> row = ParseCsvLine(lines[lineIndex].c_str(), delim);
            uint32_t displayId = 0;
            if (!ParseU32(CsvField(row, cDisplay), &displayId) || displayId == 0) continue;

            SidecarMaterialEntry e = {};
            ParseU32(CsvField(row, cModelIndex), &e.modelIndex);
            e.modelColumn = ParseModelColumn(CsvField(row, cModelColumn));
            if (e.modelColumn == static_cast<uint32_t>(-1))
                e.modelColumn = ParseModelColumn(CsvField(row, cModelIndex));
            if (cTextureType >= 0)
                ParseU32(CsvField(row, cTextureType), &e.textureType);

            CopyString(e.folder, sizeof(e.folder), CsvField(row, cFolder));
            CopyString(e.model, sizeof(e.model), CsvField(row, cModel));
            CopyString(e.texture, sizeof(e.texture), CsvField(row, cTexture));
            CopyString(e.targetMode, sizeof(e.targetMode), CsvField(row, cTargetMode));
            if (!e.texture[0]) continue;

            g_sidecarMaterials[displayId].push_back(e);
            ++loaded;
        }

        EquipLog("material sidecar '%s': data rows=%zu loaded=%u skipped=%zu%s", path, lines.size() - 1, loaded,
            lines.size() - 1 - loaded,
            loaded ? "" : "   <-- NOTHING LOADED: check the header column names and the row values");
    }

    // WXLItemEntryDisplay.csv / LoadItemDisplaySidecarFile (ItemEntry -> DisplayID -> Folder,
    // feeding g_sidecarItemDisplay / g_sidecarModelFolder) used to load here, solely for the old
    // weapon model-swap path's LookupItemDisplayId/PatchWeaponModelByDisplayId lookups. Both are
    // gone -- WeaponExtension.cpp's own WXLWeaponModels.csv/WXLWeaponTextures.csv sidecars replace
    // this entirely for weapons, keyed directly by DisplayID with no itemEntry indirection needed.
    static void LoadSidecarModels()
    {
        if (g_sidecarLoaded) return;
        g_sidecarLoaded = true;

        // <root>\WXL first (where the files live now), then the old places
        LoadSidecarFile("WXL\\WXLItemDisplayModels.csv");
        LoadMaterialSidecarFile("WXL\\WXLItemDisplayModelMaterials.csv");
        LoadSidecarFile("WXLItemDisplayModels.csv");
        LoadSidecarFile("DBFilesClient\\WXLItemDisplayModels.csv");
        LoadMaterialSidecarFile("WXLItemDisplayModelMaterials.csv");
        LoadMaterialSidecarFile("DBFilesClient\\WXLItemDisplayModelMaterials.csv");

        WIN32_FIND_DATAA fd = {};
        HANDLE h = FindFirstFileA("Data\\*.MPQ", &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::string path = "Data\\";
                path += fd.cFileName;
                path += "\\DBFilesClient\\WXLItemDisplayModels.csv";
                LoadSidecarFile(path.c_str());
                path = "Data\\";
                path += fd.cFileName;
                path += "\\DBFilesClient\\WXLItemDisplayModelMaterials.csv";
                LoadMaterialSidecarFile(path.c_str());
            }
            while (FindNextFileA(h, &fd));
            FindClose(h);
        }

        EquipLog("sidecar table ready: displays=%zu materialDisplays=%zu",
                 g_sidecarModels.size(), g_sidecarMaterials.size());

        // Weapon eager preload (formerly this function's [EagerPreload] Weapons check calling
        // PreregisterSidecarWeapons) has moved to WeaponExtension.cpp's own LoadWeaponSidecar,
        // which reads the same ini key independently.
    }

    // ─── Path builders ────────────────────────────────────────────────────────────

    // Builds the virtual M2 path: "Item\ObjectComponents\<folder>\[<stem>\]<stem>_<race>[_]<gender>.mdx"
    // Folder priority: customFolder > collection/cape stem inference > slotFolder.
    // flags: 0x2=no gender, 0x4=no race, 0x20=subfolder, 0x40=new _Hu_F underscore between race+gender.
    static void BuildSlotPath(char* buf, const char* modelName,
                               const char* raceCode, const char* genderStr,
                               uint32_t flags, const char* slotFolder, bool isCollection,
                               const char* customFolder = nullptr)
    {
        bool appendRace   = !(flags & 0x4);
        bool appendGender = !(flags & 0x2);
        bool subFolder    = (flags & 0x20) != 0;
        bool newSuffix    = (flags & 0x40) != 0;

        const char* folder = InferObjectComponentFolder(modelName, isCollection, customFolder, slotFolder);

        char* p = buf;
        for (const char* s = "Item\\ObjectComponents\\"; *s; ) *p++ = *s++;
        for (const char* s = folder; *s; )                     *p++ = *s++;
        *p++ = '\\';

        const char* lastDot = nullptr;
        for (const char* s = modelName; *s; s++) if (*s == '.') lastDot = s;
        size_t stemLen = lastDot ? static_cast<size_t>(lastDot - modelName) : std::strlen(modelName);

        if (subFolder)
        {
            for (size_t i = 0; i < stemLen; ++i) *p++ = modelName[i];
            *p++ = '\\';
        }
        for (size_t i = 0; i < stemLen; ++i) *p++ = modelName[i];

        if (!appendRace && !appendGender)
        {
            *p++ = '.'; *p++ = 'm'; *p++ = 'd'; *p++ = 'x'; *p = '\0';
            return;
        }

        *p++ = '_';
        if (appendRace)   for (const char* s = raceCode;  *s; ) *p++ = *s++;
        if (newSuffix && appendRace && appendGender) *p++ = '_';
        if (appendGender) for (const char* s = genderStr; *s; ) *p++ = *s++;
        *p++ = '.'; *p++ = 'm'; *p++ = 'd'; *p++ = 'x'; *p = '\0';
    }

    // ─── [Equip] RenderMode=Direct ─────────────────────────────────────────────────
    //
    // What the baked path does to a COPY of the model (VPathPopulate), this does to the INSTANCE of the real model:
    //   materials : the "<type>=<blp>|<type>=<blp>" spec (WXLItemDisplayModelMaterials.csv) -> CM2Model::ReplaceTexture(type, tex),
    //               i.e. every texture record declaring that type shows that texture, for this instance only. First entry of a type
    //               wins, exactly like the bake ("the first patch claims every record of that type"). Done AFTER the entry's own
    //               texBuf was bound to type 2, so a material row for type 2 overrides it, as it does in the bake.
    //   geosets   : the merged filter of the group -> every skin section of the instance hidden, then the listed ones shown
    //               (CM2Model::SetGeometryVisible). The shared skin is never modified, so other characters wearing the same model with
    //               other geosets are unaffected. (The baked path must collapse triangles in a per-character skin copy for this.)
    // Both are queued by the engine until the model has loaded, and replayed in order.

    // Decides, once per entry, whether it is drawn directly. Only entries that the baked path would have generated a virtual model for
    // are candidates (NeedsVirtualModel); a model carrying a WXLHelmOffsets.csv offset/scale stays baked, since that lives in the bytes.
    static bool WantsDirect(const AttachEntry& e) noexcept
    {
        if (!RenderModeDirect() || !NeedsVirtualModel(e)) return false;
        if (!eng::HasDirectApi())
        {
            EquipLog("  RenderMode=Direct: this core has no per-instance texture/geoset API, '%s' stays baked", e.keyBuf);
            return false;
        }
        if (eng::ModelNeedsBake(e.keyBuf))
        {
            EquipLog("  RenderMode=Direct: '%s' has a WXLHelmOffsets.csv offset/scale, stays baked", e.keyBuf);
            return false;
        }
        return true;
    }

    // Textures of a direct instance: a "<type>=<blp>|<type>=<blp>" spec -> ReplaceTexture per declared type, first row of a type wins.
    // Shared by armor (ApplyDirectAppearance), held weapons (ApplyDirectWeapon) and, in its own module, creatures.
    static void ApplyDirectMaterials(void* rctx, const char* spec, const char* phase)
    {
        if (!rctx) return;

        uint32_t doneTypes[16] = {};
        uint32_t nDone = 0;
        const char* part = spec;
        while (part && *part)
        {
            const char* end = part;
            while (*end && *end != '|') ++end;
            const char* eq = part;
            while (eq < end && *eq != '=') ++eq;
            if (eq < end)
            {
                uint32_t type = 0;
                bool typeOk = eq > part;
                for (const char* q = part; q < eq; ++q)
                {
                    if (*q >= '0' && *q <= '9') type = type * 10u + static_cast<uint32_t>(*q - '0');
                    else if (*q != ' ' && *q != '\t') { typeOk = false; break; }
                }
                const char* path = eq + 1;
                while (path < end && (*path == ' ' || *path == '\t')) ++path;
                const char* pathEnd = end;
                while (pathEnd > path && (pathEnd[-1] == ' ' || pathEnd[-1] == '\t')) --pathEnd;
                const size_t pathLen = static_cast<size_t>(pathEnd - path);

                bool seen = false;
                for (uint32_t k = 0; k < nDone; ++k) if (doneTypes[k] == type) { seen = true; break; }
                if (typeOk && pathLen > 0 && pathLen < 264 && !seen)
                {
                    if (nDone < 16) doneTypes[nDone++] = type;
                    char tex[264];
                    std::memcpy(tex, path, pathLen);
                    tex[pathLen] = '\0';
                    void* handle = SafeLoadResourceOrFallback(tex, 0, type, phase);
                    if (handle)
                    {
                        eng::BindTexType(rctx, type, handle);
                        EquipLog("  %s Direct: textureType=%u -> '%s'", phase, type, tex);
                    }
                    else
                        EquipLog("  %s Direct: textureType=%u '%s' failed to load (fallback also failed), left as the model has it",
                                 phase, type, tex);
                }
            }
            if (!*end) break;
            part = end + 1;
        }

    }

    static void ApplyDirectAppearance(void* rctx, const std::vector<AttachEntry>& entries, const AttachEntry& head,
                                      const char* phase)
    {
        if (!rctx) return;

        // 1. textures, by declared type
        ApplyDirectMaterials(rctx, head.matTexBuf, phase);

        // 2. geosets: the union of the filters of every entry of this group
        GeosetFilter merged = {};
        for (const auto& e2 : entries)
        {
            if (!SameAttachModelGroup(e2, head)) continue;
            for (uint32_t fi = 0; fi < e2.geoFilter.count && merged.count < 16; ++fi)
            {
                bool dup = false;
                for (uint32_t fj = 0; fj < merged.count; ++fj)
                    if (merged.ids[fj] == e2.geoFilter.ids[fi]) { dup = true; break; }
                if (!dup) merged.ids[merged.count++] = e2.geoFilter.ids[fi];
            }
        }
        if (merged.count > 0)
        {
            eng::SetGeosetVisible(rctx, 0, 0xFFFF, false);
            for (uint32_t i = 0; i < merged.count; ++i)
                eng::SetGeosetVisible(rctx, merged.ids[i], merged.ids[i], true);
            EquipLog("  %s Direct: geosets shown=%u [%u %u %u %u], every other section of the instance hidden", phase, merged.count,
                     merged.ids[0], merged.count > 1 ? merged.ids[1] : 0, merged.count > 2 ? merged.ids[2] : 0,
                     merged.count > 3 ? merged.ids[3] : 0);
        }
    }

    // True when the client can open the model the virtual M2 path 'mdxPath' stands for: lowercased, .mdx -> .m2 (the same
    // normalisation VPathPopulate reads the real file with). When the host API has no fileExists the answer is "yes", so
    // nothing changes without it.
    static bool ModelFileExists(const char* mdxPath) noexcept
    {
        const WxlApi* api = wxl::module::Api();
        if (!api || !WXL_API_HAS(api, fileExists) || !api->fileExists) return true;
        char norm[264];
        size_t n = 0;
        for (const char* s = mdxPath; *s && n + 1 < sizeof(norm); ++s)
            norm[n++] = static_cast<char>(std::tolower(static_cast<unsigned char>(*s)));
        norm[n] = '\0';
        char* lastDot = nullptr;
        for (char* q = norm; *q; ++q) if (*q == '.') lastDot = q;
        if (lastDot && std::strcmp(lastDot, ".mdx") == 0 && (lastDot + 4) < norm + sizeof(norm))
        { lastDot[1] = 'm'; lastDot[2] = '2'; lastDot[3] = '\0'; }
        return api->fileExists(norm) != 0;
    }

    // BuildSlotPath, plus the [Equip] SuffixFallback cycle. With the toggle off this is exactly BuildSlotPath. With it on:
    // the path of the configured flags is tried first; when the client cannot open that model, these suffix logics follow, in
    // this order, and the first path that exists wins (identical paths are tried once):
    //   1. _race_gender  (0x40, "Retail"/"New":  leather_x_helm_Ni_F)
    //   2. _racegender   (no 0x40, "Legacy":     leather_x_helm_NiF)
    //   3. _race only    (gender dropped)
    //   4. _gender only  (race dropped)
    //   5. no suffix     ("Exact")
    // The subfolder bit (0x20) of the configured flags is kept in every attempt. Returns true when the model was found by
    // some logic or the cycle did not run; false when EVERY logic failed (outPath then holds the configured logic's path, so
    // the log and the engine's not-found name still show what the CSV asked for).
    static bool BuildSlotPathWithSuffixFallback(char* buf, const char* modelName,
                                                const char* raceCode, const char* genderStr,
                                                uint32_t flags, const char* slotFolder, bool isCollection,
                                                const char* customFolder, const char* what)
    {
        BuildSlotPath(buf, modelName, raceCode, genderStr, flags, slotFolder, isCollection, customFolder);
        if (!SuffixFallback()) return true;

        const WxlApi* api = wxl::module::Api();
        if (!api || !WXL_API_HAS(api, fileExists) || !api->fileExists) return true; // cannot probe: leave as configured

        if (ModelFileExists(buf)) return true; // the configured logic works: nothing to cycle

        const uint32_t keep = flags & 0x20u;
        const uint32_t candidates[] = {
            keep | 0x40u,                  // _race_gender
            keep,                          // _racegender
            keep | 0x2u,                   // _race   (no gender)
            keep | 0x4u,                   // _gender (no race)
            keep | 0x2u | 0x4u,            // exact, no suffix
        };
        static const char* const kNames[] = { "_race_gender", "_racegender", "_race", "_gender", "(no suffix)" };

        char tried[8][264];
        size_t triedCount = 0;
        std::strncpy(tried[triedCount], buf, sizeof(tried[0]) - 1);
        tried[triedCount][sizeof(tried[0]) - 1] = '\0';
        ++triedCount;

        EquipLog("  SuffixFallback[%s]: '%s' not found, cycling suffix logics", what ? what : "?", buf);
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i)
        {
            char cand[264];
            BuildSlotPath(cand, modelName, raceCode, genderStr, candidates[i], slotFolder, isCollection, customFolder);
            bool dup = false;
            for (size_t j = 0; j < triedCount; ++j)
                if (_stricmp(tried[j], cand) == 0) { dup = true; break; }
            if (dup) continue;
            if (triedCount < sizeof(tried) / sizeof(tried[0]))
            {
                std::strncpy(tried[triedCount], cand, sizeof(tried[0]) - 1);
                tried[triedCount][sizeof(tried[0]) - 1] = '\0';
                ++triedCount;
            }
            const bool ok = ModelFileExists(cand);
            EquipLog("  SuffixFallback[%s]: try %s '%s' -> %s", what ? what : "?", kNames[i], cand, ok ? "FOUND" : "missing");
            if (ok)
            {
                std::strncpy(buf, cand, 263);
                buf[263] = '\0';
                return true;
            }
        }
        EquipLog("  SuffixFallback[%s]: every suffix logic failed for '%s'", what ? what : "?", modelName);
        return false;
    }

    // Builds the virtual BLP texture path.
    // flags: 0x8=append race, 0x10=append gender, 0x20=subfolder, 0x40=new underscore.
    // modelStem: when 0x20 set, names the subfolder after the model stem (not the texture name).
    static void BuildTexPath(char* buf, size_t bufSz, const char* texName,
                              const char* raceCode, const char* genderStr,
                              uint32_t flags, const char* slotFolder, bool isCollection,
                              const char* customFolder = nullptr, const char* modelStem = nullptr)
    {
        bool appendRace   = (flags & 0x8) != 0;
        bool appendGender = (flags & 0x10) != 0;
        bool subFolder    = (flags & 0x20) != 0;
        bool newSuffix    = (flags & 0x40) != 0;

        char explicitFolder[32] = {};
        const char* texStem = texName;
        for (const char* s = texName; *s; ++s)
        {
            if (*s != '\\' && *s != '/') continue;
            size_t folderLen = static_cast<size_t>(s - texName);
            if (folderLen > 0 && folderLen < sizeof(explicitFolder)
                && IsKnownObjectComponentFolder(texName, folderLen))
            {
                std::memcpy(explicitFolder, texName, folderLen);
                explicitFolder[folderLen] = '\0';
                texStem = s + 1;
            }
            break;
        }

        const char* subBase = (modelStem && *modelStem) ? modelStem : texStem;
        const char* folder = InferObjectComponentFolder(subBase, isCollection, customFolder, slotFolder);
        if (explicitFolder[0]) folder = explicitFolder;
        size_t subBaseLen = std::strlen(subBase);
        for (const char* s = subBase; *s; s++)
            if (*s == '.') { subBaseLen = static_cast<size_t>(s - subBase); break; }

        char tmp[264];
        char* p = tmp;
        for (const char* s = "Item\\ObjectComponents\\"; *s; ) *p++ = *s++;
        for (const char* s = folder; *s; )                     *p++ = *s++;
        *p++ = '\\';
        if (subFolder)
        {
            for (size_t i = 0; i < subBaseLen; ++i) *p++ = subBase[i];
            *p++ = '\\';
        }
        for (const char* s = texStem; *s; ) *p++ = *s++;
        if (appendRace || appendGender)
        {
            *p++ = '_';
            if (appendRace)   for (const char* s = raceCode;  *s; ) *p++ = *s++;
            if (newSuffix && appendRace && appendGender) *p++ = '_';
            if (appendGender) for (const char* s = genderStr; *s; ) *p++ = *s++;
        }
        *p++ = '.'; *p++ = 'b'; *p++ = 'l'; *p++ = 'p'; *p = '\0';
        std::strncpy(buf, tmp, bufSz - 1);
        buf[bufSz - 1] = '\0';
    }

    static bool MaterialEntryMatches(const SidecarMaterialEntry& e,
                                     uint32_t modelColumn,
                                     uint32_t partIndex,
                                     const char* modelName) noexcept
    {
        const bool hasModelName = e.model[0] != '\0';
        if (hasModelName && !ModelStemMatches(e.model, modelName)) return false;
        if (!hasModelName &&
            e.modelColumn != static_cast<uint32_t>(-1) &&
            e.modelColumn != modelColumn)
            return false;
        if (hasModelName &&
            modelColumn != static_cast<uint32_t>(-1) &&
            e.modelColumn != static_cast<uint32_t>(-1) &&
            e.modelColumn != modelColumn)
            return false;

        if (!hasModelName && e.modelColumn == static_cast<uint32_t>(-1) &&
            e.modelIndex != static_cast<uint32_t>(-1))
        {
            const bool columnKnown = modelColumn != static_cast<uint32_t>(-1);
            const bool columnMatch = columnKnown &&
                (e.modelIndex == modelColumn || e.modelIndex == modelColumn + 1);
            const bool partMatch = e.modelIndex == partIndex || e.modelIndex == partIndex + 1;
            if (!columnMatch && !partMatch)
                return false;
        }

        return e.texture[0] != '\0';
    }

    // Armor-side texture-value-baking loop. Bakes each matching sidecar material row's Texture
    // into every texture-unit record on the model declaring that row's TextureType, via
    // PatchTargetedMaterialTextures's TextureType-only matching in VirtualPath.cpp. The CSV's
    // Layer, SkinSectionIDs, BatchIndexes, TargetSkinSectionIDs, and TargetBatchIndexes columns are
    // no longer read at all (see LoadMaterialSidecarFile / SidecarMaterialEntry) -- there is no
    // hide/edgefade/targeted-batch overlay any more. A row with TargetMode=Hide (or a
    // __hide__/hide texture value) is simply skipped, since there is no longer any data source to
    // say which batches such a row would apply to. Weapons no longer use this table at all --
    // WeaponExtension.cpp's own material patch spec builder replaced the old weapon fallback
    // counterpart that used to sit here (BuildMaterialPatchSpecWeaponFallback, removed).
    static void BuildMaterialPatchSpecArmor(char* out, size_t outSz,
                                            uint32_t displayId,
                                            uint32_t modelColumn,
                                            uint32_t partIndex,
                                            const char* modelName,
                                            const char* raceCode,
                                            const char* genderStr,
                                            const char* slotFolder,
                                            bool isCollection,
                                            const char* customFolder,
                                            const char* modelStem)
    {
        if (!out || outSz == 0) return;
        out[0] = '\0';

        auto it = g_sidecarMaterials.find(displayId);
        if (it == g_sidecarMaterials.end()) return;

        size_t used = 0;
        for (const SidecarMaterialEntry& m : it->second)
        {
            if (!MaterialEntryMatches(m, modelColumn, partIndex, modelName)) continue;
            if (m.textureType == static_cast<uint32_t>(-1)) continue; // no type, nothing to key off
            if (!m.texture[0]) continue;
            if (ContainsCI(m.targetMode, "Hide") ||
                StartsWithCI(m.texture, "__hide__") || StartsWithCI(m.texture, "hide"))
                continue; // hide is no longer supported; skip rather than emit a dead entry

            char texPath[264] = {};
            const char* folder = m.folder[0] ? m.folder : customFolder;
            BuildTexPath(texPath, sizeof(texPath), m.texture, raceCode, genderStr, 0,
                         slotFolder, isCollection, folder, modelStem);
            if (!texPath[0]) continue;

            char item[768];
            int n = std::snprintf(item, sizeof(item), "%s%u=%s",
                                  used ? "|" : "", m.textureType, texPath);
            if (n <= 0) continue;
            const size_t len = static_cast<size_t>(n);
            if (len >= sizeof(item) || used + len >= outSz) break;
            std::memcpy(out + used, item, len);
            used += len;
            out[used] = '\0';
        }
    }


    // ─── Geoset filter ────────────────────────────────────────────────────────────

    // Zeros rawTri (skin->indices) for submeshes whose skinSectionId is not in the filter.
    // Must run before kFinalizeSkin builds the D3D index buffer — the GPU IB is static after
    // that point. Called from OnM2SkinFinalize (the primary path) and Phase3 (fallback for
    // the rare sync-load case where the model is already available at equip time).
    static void ApplyRawTriFilter(void* skin, const GeosetFilter& filter) noexcept
    {
        // The core collapses the triangles of every submesh whose id is not listed (EquipHost.cpp FilterSkin).
        if (!skin || filter.count == 0) return;
        eng::FilterSkin(skin, filter.ids, filter.count);
    }

    // ─── Detach / rebuild ─────────────────────────────────────────────────────────

    // Erases all entries for (cmo, equipSlot) and issues the minimal set of DetachSlot calls
    // (deduplicating by attach_id to avoid double-detach corrupting the scene-graph linked list).
    static void DetachSlotEntries(void* cmo, uint32_t equipSlot)
    {
        auto it = g_attached.find(cmo);
        if (it == g_attached.end()) return;

        // Current live sub_obj (read fresh; may differ from stored sub_obj after re-login).
        void* curSubObj = eng::CmoModel(cmo);

        struct DetachPair { void* subObj; uint32_t attachId; };
        DetachPair pairs[8]; uint32_t nPairs = 0;
        auto addPair = [&](void* so, uint32_t aid)
        {
            if (!so || aid == static_cast<uint32_t>(-1) || nPairs >= 8) return;
            for (uint32_t k = 0; k < nPairs; ++k)
                if (pairs[k].subObj == so && pairs[k].attachId == aid) return;
            pairs[nPairs++] = { so, aid };
        };

        auto& vec = it->second;
        for (size_t i = 0; i < vec.size(); )
        {
            AttachEntry& e = vec[i];
            if (e.equipSlot != equipSlot) { ++i; continue; }
            if (e.renderCtx)
                addPair(curSubObj ? curSubObj : e.subObj, e.attachId);
            vec.erase(vec.begin() + static_cast<ptrdiff_t>(i));
        }

        for (uint32_t k = 0; k < nPairs; ++k)
            eng::DetachSlot(pairs[k].subObj, pairs[k].attachId);

        if (vec.empty()) g_attached.erase(it);
    }

    // Detaches all unique attach_ids in g_attached[cmo], then re-attaches each unique
    // (keyBuf, attachId, texBuf) combination via GetRenderCtx → (BindTexSlot) → AttachToScene.
    // render_ctx values in entries are rebuilt transient each time; called on every equip/unequip.
    static void RebuildAllModels(void* cmo)
    {
        auto it = g_attached.find(cmo);
        if (it == g_attached.end() || it->second.empty()) return;
        auto& entries = it->second;

        void* subObj = eng::CmoModel(cmo);
        if (!subObj) { EquipLog("  RebuildAllModels: subObj null, bail"); return; }

        // GetRenderCtx (sub_81f8f0) must be called with the scene-node's owner (owner28), NOT
        // with our slot-dispatch 'cmo'. The slot-dispatch ECX is a wrapper object whose +4
        // hash-table pointer is always null. The real CMO — the object that owns the M2 hash
        // table — is the scene node's back-pointer at kOffSceneNodeOwner (+0x28). This matches
        // how vanilla's sub_4eaa70 calls sub_81f8f0: it dereferences *(sub_obj+0x28) first.
        // If owner28 is null the CMO is not yet fully initialised; bail so OnM2PerFrameUpdate
        // can retry via the pending-attach sweep.
        void* owner28 = eng::ModelScene(subObj);
        if (!owner28) { EquipLog("  RebuildAllModels: owner28 null, bail (deferred)"); return; }

        EquipLog("  RebuildAllModels: %zu entries, subObj=0x%p owner28=0x%p",
                 entries.size(), subObj, owner28);

 for (auto& e : entries) { e.renderCtx = nullptr; e.subObj = subObj; e.perFrameLogged = false; e.seqSyncPrimed = false; }
//        // Reset all state tied to the previous render context.
//        for (auto& e : entries)
//        {
//            e.renderCtx = nullptr;
//            e.subObj = subObj;
//            e.boneRemap = {};
//            e.perFrameLogged = false;
//            e.charSweepApplied = false;
//            e.bbpLogDone = false;
//            e.cloneBbpLogDone = false;
//        }
        // Pre-phase: build virtual paths for collection entries and populate the serve table.
        // Each unique (keyBuf, attachId, texBuf) collection group gets one merged geoset filter and one
        // virtual key encoding (cmo × model × geosets × texture). GetRenderCtx with this key
        // guarantees a cache miss on every distinct filter/texture combination, forcing a fresh
        // async load and an OnM2SkinFinalize fire with the correct merged filter.
        for (size_t i = 0; i < entries.size(); ++i)
        {
            AttachEntry& e = entries[i];
            if (!NeedsVirtualModel(e)) continue;
            // Reset every pass: AttachEntry persists across RebuildAllModels calls (it's mutated in
            // place in g_attached[cmo], not reallocated), so a stale true here from a previous failed
            // attempt would permanently skip this slot even after the underlying file/data problem is
            // fixed and a later populate call succeeds. Only this pass's result should count. Done as
            // its own pass (not inline below) because the group-dedup skip further down means a later
            // sibling's turn in the main loop can run after the group owner already set this true for
            // it -- resetting inline there would silently undo that.
            e.virtualPopulateFailed = false;
        }
        for (size_t i = 0; i < entries.size(); ++i)
        {
            AttachEntry& e = entries[i];
            if (!NeedsVirtualModel(e) || e.direct) continue; // direct entries are never baked
            // Skip if a sibling already processed this (keyBuf, attachId, texBuf) group.
            bool done = false;
            for (size_t j = 0; j < i; ++j)
            {
                AttachEntry& prev = entries[j];
                if (NeedsVirtualModel(prev) && SameAttachModelGroup(prev, e)) { done = true; break; }
            }
            if (done) continue;

            // Merge geoset IDs within this (keyBuf, attachId, texBuf) group.
            // texBuf is fixed per group — e.texBuf is the canonical texture for this virtual model.
            uint16_t mergedIds[16]; uint32_t mergedCount = 0;
            for (auto& e2 : entries)
            {
                if (!SameAttachModelGroup(e2, e)) continue;
                for (uint32_t fi = 0; fi < e2.geoFilter.count && mergedCount < 16; ++fi)
                {
                    bool dup = false;
                    for (uint32_t fj = 0; fj < mergedCount; ++fj)
                        if (mergedIds[fj] == e2.geoFilter.ids[fi]) { dup = true; break; }
                    if (!dup) mergedIds[mergedCount++] = e2.geoFilter.ids[fi];
                }
            }

            // Build the virtual key and ensure bytes are in the serve table.
            char mangled[264];
            const size_t mangledLen =
                VPathBuildKey(mangled, sizeof(mangled), cmo, e.keyBuf, mergedIds, mergedCount,
                              e.texBuf, e.mergeKey, e.matTexBuf);
            const bool vpathReady = mangledLen != 0 &&
                VPathPopulate(cmo, e.keyBuf, mergedIds, mergedCount, e.texBuf, e.mergeKey, e.matTexBuf);
            EquipLog("  VPath: '%s' tex='%s' mat='%s' -> '%s' (merged=%u mergeKey=0x%X)",
                     e.keyBuf, e.texBuf, e.matTexBuf, vpathReady ? mangled : "(disabled)",
                     mergedCount, e.mergeKey);
            if (!vpathReady)
            {
                // Real backing file could not be read (see the VPathPopulate log line just above).
                // Mark this whole (keyBuf, attachId, texBuf) group so Phase1 skips it outright instead
                // of silently retrying the same already-proven-bad raw path.
                for (auto& e2 : entries)
                    if (NeedsVirtualModel(e2) && SameAttachModelGroup(e2, e))
                        e2.virtualPopulateFailed = true;
                continue;
            }

            // Propagate the mangled key to all entries in this (keyBuf, attachId, texBuf) group.
            for (auto& e2 : entries)
            {
                if (NeedsVirtualModel(e2) && SameAttachModelGroup(e2, e))
                    std::memcpy(e2.mangledKeyBuf, mangled, sizeof(e2.mangledKeyBuf));
            }
        }

        // Phase 1 — GetRenderCtx before DetachSlot.
        // hkSlotDispatch (GameHooks.cpp) runs vanilla first: it calls GetRenderCtx + AttachToScene
        // + ReleaseRenderCtx, leaving refcount=1 held by the scene. If we called DetachSlot first
        // the scene would release its ref (refcount→0, node freed), leaving a dangling pointer in
        // the hash bucket. Subsequent GetRenderCtx reads that dangling value and crashes at
        // sub_81c390+0x170 (mov eax,[esi+0x14c]) where esi=0x206 (freed-heap garbage).
        // Getting our ref first keeps the node alive through the detach step.
        //
        // g_currentRebuildCmo enables OnM2SkinFinalize to apply the geoset filter during the
        // synchronous load that fires kFinalizeSkin inside GetRenderCtx for virtual-path entries
        // (in-process byte serving has no IPC delay, so the model loads and finalizes before
        // GetRenderCtx returns — before entry.renderCtx is set). Cleared after Phase1.
        g_currentRebuildCmo = cmo;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            AttachEntry& e = entries[i];
            if (e.renderCtx) continue;  // already set by a sibling
            if (UsesBareCube(e))
            {
                // [Equip] SuffixFallback: every suffix logic failed. Ask the engine for the raw (missing) path: it answers
                // with its own not-found model (the cube). That context is NOT a real mesh, so Phase3 attaches it bare.
                void* cube = SafeGetRenderCtx(owner28, e.keyBuf);
                EquipLog("  Phase1 NOT-FOUND CUBE key='%s' -> 0x%p", e.keyBuf, cube);
                if (cube)
                {
                    for (size_t j = i; j < entries.size(); ++j)
                    {
                        AttachEntry& e2 = entries[j];
                        if (!e2.renderCtx && SameAttachModelGroup(e2, e))
                            e2.renderCtx = cube;
                    }
                }
                continue;
            }
            if (e.virtualPopulateFailed)
            {
                // The real backing file for this entry was already proven unreadable when the
                // virtual-path population pass ran above -- do not retry via e.keyBuf. The native
                // GetRenderCtx can return a non-null placeholder/error-model context for a path it
                // can't actually load, and that placeholder's internal layout does not match what
                // BuildBoneRemap/the geoset filter downstream assumes for this slot, which is what
                // was crashing here. Skip the attach entirely instead: no model for this slot this
                // frame is a visible miss, not a memory-safety violation.
                EquipLog("  Phase1 SKIP (virtual populate failed) key='%s'", e.keyBuf);
                continue;
            }

            const char* p1Key = e.mangledKeyBuf[0] ? e.mangledKeyBuf : e.keyBuf;
            void* rctx = SafeGetRenderCtx(owner28, p1Key);
            EquipLog("  Phase1 GetRenderCtx key='%s' -> 0x%p", p1Key, rctx);
            if (!rctx) continue;

            // Propagate to all siblings sharing (keyBuf, attachId, texBuf).
            for (size_t j = i; j < entries.size(); ++j)
            {
                AttachEntry& e2 = entries[j];
                if (!e2.renderCtx && SameAttachModelGroup(e2, e))
                    e2.renderCtx = rctx;
            }
        }
        g_currentRebuildCmo = nullptr;

        // Phase 2 — DetachSlot all unique attach_ids (dedup avoids double-detach crash in sub_827560).
        // Also detach the slot config's vanilla default attach points: g_origSlotDispatch (which runs
        // before our event) calls sub_4eaa70 which attaches to defAttach1/defAttach2. Without removing
        // these, the vanilla model shows at its default position alongside our custom attachments.
        uint32_t detached[22] = {}; uint32_t nDetached = 0;
        auto detachOnce = [&](uint32_t aid) {
            if (aid == static_cast<uint32_t>(-1) || nDetached >= 22) return;
            for (uint32_t i = 0; i < nDetached; ++i) if (detached[i] == aid) return;
            EquipLog("  Phase2 DetachSlot attachId=%u subObj=%p", aid, subObj);
            SafeDetachSlot(subObj, aid);
            EquipLog("  Phase2 DetachSlot attachId=%u done", aid);
            detached[nDetached++] = aid;
        };
        for (auto& e : entries)
        {
            detachOnce(e.attachId);
            if (ShouldDetachDefaultAttachPoints(e))
            {
                detachOnce(kSlotConfig[e.equipSlot].defAttach1);
                detachOnce(kSlotConfig[e.equipSlot].defAttach2);
            }
        }

        // Phase 3 — Bind texture, AttachToScene, geoset filter, release ref.
        // Process each unique (keyBuf, attachId, texBuf) once; siblings share the same render_ctx.
        for (size_t i = 0; i < entries.size(); ++i)
        {
            AttachEntry& e = entries[i];
            if (!e.renderCtx)
            {
                // renderCtx is null for two reasons:
                //   (a) Collection entry evicted by Phase 2.5 (model was loaded): re-acquire fresh rctx.
                //   (b) Non-collection entry whose Phase1 GetRenderCtx failed: skip.
                // Loading collection entries are NOT nulled by Phase 2.5; they reach here with a
                // non-null renderCtx (Phase1's rctx) and fall through to the attach below.
                if (!NeedsVirtualModel(e)) continue;
                if (e.virtualPopulateFailed) continue; // no real model to re-acquire (a cube entry has its ctx from Phase1)
                const char* p3Key = e.mangledKeyBuf[0] ? e.mangledKeyBuf : e.keyBuf;
                void* rctx = SafeGetRenderCtx(owner28, p3Key);
                EquipLog("  Phase3[%zu] collection re-acquire key='%s' -> 0x%p", i, p3Key, rctx);
                if (!rctx) continue;
                e.renderCtx = rctx;
                for (size_t j = i + 1; j < entries.size(); ++j)
                {
                    AttachEntry& e2 = entries[j];
                    if (!e2.renderCtx && NeedsVirtualModel(e2) && SameAttachModelGroup(e2, e))
                        e2.renderCtx = rctx;
                }
            }

            // Skip siblings — only the first occurrence of each (keyBuf, attachId, texBuf) does the attach.
            bool alreadyAttached = false;
            for (size_t j = 0; j < i; ++j)
            {
                AttachEntry& prev = entries[j];
                if (prev.renderCtx && SameAttachModelGroup(prev, e))
                { alreadyAttached = true; break; }
            }
            if (alreadyAttached) continue;

            void* rctx = e.renderCtx;
            bool isCollection = IsCollectionEntry(e);

            if (UsesBareCube(e))
            {
                // The engine's not-found cube: attach it as is. No texture bind, no bone remap, no geoset filter -- all of
                // those assume the layout of the real mesh. boneRemap.resolved=true with count 0 makes the per-frame and
                // palette code treat the entry as "already resolved, nothing to remap" instead of retrying on the cube.
                EquipLog("  Phase3[%zu] attach NOT-FOUND CUBE attach=%u rctx=0x%p", i, e.attachId, rctx);
                eng::AttachToScene(rctx, subObj, e.attachId, isCollection);
                for (auto& e2 : entries)
                {
                    if (!SameAttachModelGroup(e2, e)) continue;
                    e2.boneRemap = {};
                    e2.boneRemap.resolved = true;
                }
                eng::ReleaseRenderCtx(rctx);
                continue;
            }

            if (e.texBuf[0])
            {
                EquipLog("  Phase3[%zu] LoadResource tex='%s'", i, e.texBuf);
                void* tex = SafeLoadResourceOrFallback(e.texBuf, 0, i, "Phase3");
                EquipLog("  Phase3[%zu] LoadResource -> 0x%p", i, tex);
                if (!tex)
                {
                    EquipLog("  Phase3[%zu] texture load failed '%s' (fallback also failed), skip attach", i, e.texBuf);
                    for (auto& e2 : entries)
                        if (SameAttachModelGroup(e2, e)) e2.renderCtx = nullptr;
                    eng::ReleaseRenderCtx(rctx);
                    continue;
                }
                else
                {
                    EquipLog("  Phase3[%zu] BindTexSlot rctx=0x%p tex=0x%p", i, rctx, tex);
                    SafeBindTexSlot(rctx, tex);
                    EquipLog("  Phase3[%zu] BindTexSlot done", i);
                    // Do not release here. TextureCreate returns a handle that the render context
                    // continues to use after BindTexSlot; releasing immediately can recycle it and
                    // leave the attached M2 sampling the client's missing-texture green.
                }
            }

            // RenderMode=Direct: this instance of the REAL model gets its extra textures and its geoset visibility now (queued by the
            // engine until the model has loaded). Nothing was baked for it.
            if (e.direct) ApplyDirectAppearance(rctx, entries, e, "Phase3");

            // subObj->initFlags & 1: when set (character fully initialised), sub_831630 checks the
            // BoneIndicesByID LUT; if the attach point is absent and zero2==0 it exits silently.
            // Passing forceAttach=true (zero2=1) bypasses the early-exit for non-standard points
            // (e.g. attach_id=19) that collection M2s use.
            uint32_t subInitFlags = eng::ModelFlags(subObj);
            EquipLog("  Phase3[%zu] attach=%u rctx=0x%p subObj_initFlags=0x%X isCollection=%d",
                     i, e.attachId, rctx, subInitFlags, (int)isCollection);
            eng::AttachToScene(rctx, subObj, e.attachId, isCollection);

//            void* nativeParent = NativeParentGuarded(rctx);
            BoneRemap remap = BuildBoneRemapGuarded(rctx, subObj);
//            EquipLog("  Phase3[%zu] boneRemap.count=%u requestedParent=0x%p nativeParent=0x%p",
//                     i, (uint32_t)remap.count, subObj, nativeParent);
            EquipLog("  Phase3[%zu] boneRemap.count=%u", i, (uint32_t)remap.count);
            // Propagate boneRemap to siblings sharing (keyBuf, attachId, texBuf).
            for (auto& e2 : entries)
            {
                if (!SameAttachModelGroup(e2, e)) continue;
                if (remap.count > 0 || remap.resolved) e2.boneRemap = remap;
            }

            // Apply merged geoset filter for entries sharing this (keyBuf, attachId, texBuf).
            if (isCollection)
            {
                GeosetFilter merged = {};
                for (auto& e2 : entries)
                {
                    if (!SameAttachModelGroup(e2, e)) continue;
                    for (uint32_t fi = 0; fi < e2.geoFilter.count && merged.count < 16; ++fi)
                    {
                        bool dup = false;
                        for (uint32_t fj = 0; fj < merged.count; ++fj)
                            if (merged.ids[fj] == e2.geoFilter.ids[fi]) { dup = true; break; }
                        if (!dup) merged.ids[merged.count++] = e2.geoFilter.ids[fi];
                    }
                }
                EquipLog("  Phase3[%zu] geoFilter merged.count=%u ids=[%u %u %u %u]",
                         i, merged.count,
                         merged.count > 0 ? merged.ids[0] : 0,
                         merged.count > 1 ? merged.ids[1] : 0,
                         merged.count > 2 ? merged.ids[2] : 0,
                         merged.count > 3 ? merged.ids[3] : 0);
                void* mdl = eng::ModelShared(rctx);
                auto* skin = eng::SharedSkin(mdl);
                if (skin)
                {
                    // The GPU IB was already built by kFinalizeSkin during Phase1's synchronous
                    // GetRenderCtx load. OnM2SkinFinalize (fallback path via g_currentRebuildCmo)
                    // applied the merged filter before the IB was written. Do not call
                    // gm2::FinalizeSkin here: it calls kFinalizeSkin (0x837A40) directly,
                    // bypassing sub_838490's post-call buffer-fill step. That creates a new empty
                    // D3D buffer that never gets filled, making the model invisible.
                    EquipLog("  Phase3[%zu] skin present: IB already built by synchronous load, skip re-finalize", i);
                }
                else
                {
                    EquipLog("  Phase3[%zu] skin null: OnM2SkinFinalize will apply filter async", i);
                }
            }

            // Release our Phase-1 ref. The scene holds a ref from AttachToScene, so rctx stays
            // alive. e.renderCtx continues to point to it and is used by OnM2PerFrameUpdate.
            eng::ReleaseRenderCtx(rctx);
        }
    }

    // ─── [REMOVED] weapon ItemDisplayInfo model-swap path ──────────────────────────
    //
    // LookupItemDisplayIdNative, LookupItemDisplayId, PatchWeaponModelByDisplayId, and
    // PreregisterSidecarWeapons used to live here, feeding EquipExtension::OnWeaponVisualChange
    // and EquipExtension::OnItemDisplayLookup further down (both also removed). All of it has been
    // superseded by WeaponExtension (see WeaponExtension.cpp), which patches ItemModelData.dbc's
    // Model1/Model2 fields at the data level instead of substituting them at runtime via a live
    // OnItemDisplayLookup hook -- the same "data names the virtual path directly" convention
    // CreatureModelData already uses for creatures. That data-level approach needs no per-wearer
    // race/gender resolution (weapons are never race/gender suffixed here) and no reactive
    // per-equip trigger, so the owner28/ChrRaces/Icon2-forced-variant handling this block used to
    // do is gone with it, not just relocated.
    //
    // Also removed as dead weight once this went: the WXLItemEntryDisplay.csv sidecar table
    // (g_sidecarItemDisplay, g_sidecarModelFolder, LoadItemDisplaySidecarFile -- these existed
    // solely to feed this block's itemEntry->displayId and displayId->folder lookups),
    // BuildMaterialPatchSpecWeaponFallback (this block's only caller), WeaponVPathOverride /
    // g_weaponVPaths (only ever written here, only ever read by OnItemDisplayLookup), and
    // WeaponAttachEntry / g_weaponAttached including its OnM2PerFrameUpdate owner28 retry sweep
    // (that sweep existed only to backfill owner28 for this block's forced-race/gender path).
    //
    // Still alive and unrelated to any of this: kSlotConfig's Weapon/OffHand/Ranged rows and
    // OnItemSlotChange's handling of them (WXLItemDisplayModels.csv-driven *additional* M2
    // attachment on a weapon slot -- a different feature from swapping the weapon's own native
    // model), ParseIcon2/kFlagForceModelRaceGender/ItemDisplayInfoLookupNative (still used by the
    // armor path below), and MaterialEntryMatches/BuildMaterialPatchSpecArmor (armor's own,
    // separate material-patch builder). See source control history if the old runtime-
    // substitution approach ever needs revisiting.


    // ─── Event handler implementations ───────────────────────────────────────────

    // See the doc comment on the declaration in EquipExtension.hpp for why this exists alongside
    // OnItemSlotChange. Weapon model swapping no longer runs through this module at all -- see
    // WeaponExtension.cpp's own OnModelLoadPre for that -- so this now only kicks off the armor-
    // side sidecar load (WXLItemDisplayModels.csv / WXLItemDisplayModelMaterials.csv).
    void EquipExtension::OnModelLoadPre(const ev::ModelLoadArgs&)
    {
        LoadSidecarModels(); // no-op after the first call
    }

    // Offhand weapon-mirror override. This client has no native offhand model mirroring (a weapon
    // dual-wielded in the offhand renders identically to mainhand, backwards-looking blade/hilt and
    // all). Two mirror sources, in priority order:
    //   1. WXLWeaponModels.csv's Model1OffhandPath/Model2OffhandPath/Geoset1Offhand/Geoset2Offhand
    //      -- a correctly pre-baked mirrored model, authored and supplied externally. Always wins
    //      when present (e.g. for a weapon whose hilt/engraving detail an automatic mirror gets
    //      visibly wrong).
    //   2. Otherwise (no explicit OffhandPath row for this displayId/column), WeaponExtension.cpp's
    //      BakeWeaponDisplayOffhand reuses the mainhand bake's own virtual path VERBATIM and flags
    //      it as auto-mirrored (WeaponGetOffhandVirtualPath's outAutoMirrored out-param, below). No
    //      mesh bytes are rewritten for this case -- the mirror is applied at render time instead,
    //      every frame, by negating each bone's local-space row in its own bone palette right after
    //      the native BuildBonePalette call populates it (see ApplyOffhandAutoMirrorGuarded and
    //      OnBuildBonePalette). This replaces an earlier approach that re-baked a fully mirrored
    //      copy of the model's vertices/normals/winding/keyframes on the spot, which was crashing
    //      on equip; the render-time transform touches none of that and can't reintroduce the same
    //      crash surface, at the cost of only mirroring rigid geometry (any asymmetric detail like
    //      off-center engraving mirrors along with the rest, same as the old approach did).
    // Either way, WeaponGetOffhandVirtualPath is the single entry point this function calls --
    // (WXLWeaponModels.csv's Model1OffhandPath/Model2OffhandPath/Geoset1Offhand/Geoset2Offhand).
    //
    // ASSUMPTION FLAGGED FOR VERIFICATION: attach IDs 0 (mainhand/ITEM_VISUAL0) and 1
    // (offhand/ITEM_VISUAL1) below are the standard WoW client attachment-point convention, not
    // something confirmed against this specific client build/offset table the way every other
    // attach ID in this file (kSlotConfig, InferObjectComponentAttach) has been. If the offhand
    // weapon doesn't swap to the mirrored model, or swaps but attaches to the wrong hand bone, this
    // is the first thing to check.
    [[maybe_unused]] constexpr uint32_t kWeaponAttachMainHand = 0; // documents the pairing; only
                                                                     // kWeaponAttachOffHand is used below
    // Attachment ids in this client (GEOCOMPONENTLINKS): 0 = shield, 1 = RIGHT hand, 2 = LEFT hand. The original
    // module assumed "offhand == 1", which is the right hand: the override would have detached the mainhand weapon
    // and put the offhand model there. The offhand weapon is held in the left hand.
    constexpr uint32_t kWeaponAttachOffHand  = 2;

    // Finds the child instance vanilla's AddHandItem/AddLink already attached under `parent` at `attachId`
    // whose model file name matches `vpath` (case-insensitive, '/' == '\\', directory ignored, extension
    // ignored). The hand-item resolver already makes vanilla load the virtual offhand key, so that instance
    // is the right model AND carries all the setup AddLink performs (texture binding, item visual, flags).
    // Replacing it with a bare CreateModel+AttachToParent instance skipped that setup.
    static void* FindAttachedChildByNameGuarded(void* parent, uint32_t attachId, const char* vpath) noexcept
    {
        return eng::FindAttachedChild(parent, attachId, vpath);   // the core walks the attach list under SEH
    }

    // Renderer query (see wxl::hooks::IsModelMirrored): true for instances whose palette we mirror at runtime,
    // so CM2SceneRender can flip the cull winding for them. Only the instances actually mirrored are flagged
    // (state.rctx is nulled for explicit/authored offhand models and for geometric mirroring).
    static bool IsOffhandRuntimeMirrored(const void* model)
    {
        if (g_offhandMirrorBySubObj.empty()) return false;
        for (const auto& kv : g_offhandMirrorBySubObj)
            if (model == kv.second.rctx[0] || model == kv.second.rctx[1]) return true;
        return false;
    }

    static void HandleOffhandWeaponOverride(void* cmo, void* subObj, uint32_t displayId)
    {
        if (!subObj || displayId == 0) return; // unequip: nothing to override, native detach handles it

        char vPath[2][280] = {};
        bool mirror[2] = { false, false };
        const bool has0 = wxl::scripts::weaponextension::WeaponGetOffhandVirtualPath(
            displayId, 0, vPath[0], sizeof(vPath[0]), &mirror[0]);
        const bool has1 = wxl::scripts::weaponextension::WeaponGetOffhandVirtualPath(
            displayId, 1, vPath[1], sizeof(vPath[1]), &mirror[1]);

        // Mirror once: the render-time palette mirror below only applies when the baked bytes were NOT already
        // mirrored geometrically ([Weapons] GeometricMirror=1), otherwise the two cancel out.
        if (wxl::scripts::weaponextension::WeaponMirrorIsGeometric())
        {
            mirror[0] = false;
            mirror[1] = false;
        }

        // Forget whatever this subObj's offhand point was previously flagged for -- both columns,
        // unconditionally, every time this handler runs. Old renderCtx values may already be
        // detached/freed by the time this executes again for a re-equip; leaving them tracked risks
        // ApplyOffhandAutoMirrorGuarded later mirroring an unrelated instance that happens to get
        // allocated at the same recycled address.
        auto stateIt = g_offhandMirrorBySubObj.find(subObj);
        if (stateIt != g_offhandMirrorBySubObj.end())
        {
            stateIt->second.rctx[0] = nullptr;
            stateIt->second.rctx[1] = nullptr;
        }

        if (!has0 && !has1) return; // no offhand-mirror configured for this weapon -- leave native
                                     // vanilla attach (the mainhand bake) exactly as it already is

        EquipLog("  HandleOffhandWeaponOverride: displayId=%u col0='%s'(mirror=%d) col1='%s'(mirror=%d)",
                 displayId, has0 ? vPath[0] : "(none)", mirror[0] ? 1 : 0,
                 has1 ? vPath[1] : "(none)", mirror[1] ? 1 : 0);

        // hkSlotDispatch already ran vanilla first (same ordering as every other slot -- see the
        // comment above Phase1 in RebuildAllModels) and attached the WRONG (mainhand-baked) model
        // at the offhand attach point before this handler ever runs. Detach it, then attach the
        // correct mirrored bake(s) in its place. Get our ref before detaching, same rationale as
        // Phase1/Phase2 for armor -- see that comment for the full explanation of why the ordering
        // matters.
        void* rctx[2] = { nullptr, nullptr };

        // Column 0: vanilla already attached the right (virtual offhand) model with full AddLink setup. Reuse it.
        void* vanilla0 = has0 ? FindAttachedChildByNameGuarded(subObj, kWeaponAttachOffHand, vPath[0]) : nullptr;
        if (vanilla0)
        {
            rctx[0] = vanilla0;
            EquipLog("  HandleOffhandWeaponOverride: reusing vanilla-attached offhand instance %p (no detach/replace)", vanilla0);
        }
        else if (has0)
        {
            // Vanilla did NOT attach this model (e.g. resolver not applied): fall back to replace.
            rctx[0] = SafeGetRenderCtx(subObj, vPath[0]);
            if (rctx[0])
            {
                SafeDetachSlot(subObj, kWeaponAttachOffHand);
                eng::AttachToScene(rctx[0], subObj, kWeaponAttachOffHand, false);
            }
        }

        // Column 1 (second model, no vanilla equivalent): attach alongside, never detach column 0.
        if (has1)
        {
            rctx[1] = SafeGetRenderCtx(subObj, vPath[1]);
            if (rctx[1]) eng::AttachToScene(rctx[1], subObj, kWeaponAttachOffHand, false);
        }

        if (!rctx[0] && !rctx[1])
        {
            EquipLog("  HandleOffhandWeaponOverride: no offhand instance found/created, aborting");
            return;
        }

        // Re-flag for the (now freshly attached, or none) renderCtx values. mirror[i] is only ever
        // true when rctx[i] is the mainhand bake reused verbatim (see WeaponGetOffhandVirtualPath's
        // outAutoMirrored doc comment) -- an explicit/authored OffhandPath bake is already correct
        // geometry and must NOT be flagged, or OnBuildBonePalette would mirror it a second time.
        auto& state = g_offhandMirrorBySubObj[subObj];
        state.rctx[0] = (rctx[0] && mirror[0]) ? rctx[0] : nullptr;
        state.rctx[1] = (rctx[1] && mirror[1]) ? rctx[1] : nullptr;

        EquipLog("  HandleOffhandWeaponOverride: attached model(s) at offhand attach point "
                 "(runtime-mirror col0=%d col1=%d)",
                 state.rctx[0] != nullptr, state.rctx[1] != nullptr);
    }

    void EquipExtension::OnItemSlotChange(const ev::ItemSlotChangeArgs& a)
    {
        // DIAG (temporary -- weapon mainhand/offhand investigation): logged unconditionally, before
        // any of this function's existing branches/early-returns, specifically because the
        // modelSlot >= 14 cutoff further down means slots 15 (MainHand) and 17 (Ranged) currently
        // produce NO log output at all past this point -- only 16 (OffHand) reaches the "---
        // OnItemSlotChange" line below, via HandleOffhandWeaponOverride's own EquipLog calls. If
        // this line never appears for a mainhand/ranged equip, that's proof this event doesn't fire
        // for that slot at all (supporting the CharAddHandItem-instead-of-CharModelSlotDispatch
        // theory); if it DOES appear, the event fires but this function's own early-return is why
        // nothing further gets logged for those two slots today.
        EquipLog("[DIAG seq=%u tick=%u] OnItemSlotChange ENTRY cmo=0x%p slot=%u itemDataPtr=0x%p",
                 NextDiagSeq(), GetTickCount(), a.charModelObj, a.modelSlot, a.itemDataPtr);

        if (a.modelSlot == 16) // OffHand -- see HandleOffhandWeaponOverride's own comment. Handled
                                // separately from, and before, the armor-only cutoff just below:
                                // a weapon slot has exactly one attach point and none of the
                                // multi-entry/geoset-merge machinery below (entries/Phase1-3) applies.
                                // Purely additive on top of whatever native/WeaponExtension handling
                                // already happens for this slot -- falls through to the cutoff after.
        {
            void* subObjEarly = eng::CmoModel(a.charModelObj);
            uint32_t displayIdEarly = a.itemDataPtr ? eng::ItemDataDisplayId(a.itemDataPtr) : 0;
            HandleOffhandWeaponOverride(a.charModelObj, subObjEarly, displayIdEarly);
        }
        if (a.modelSlot >= 14) return;
        const SlotConfig& cfg = kSlotConfig[a.modelSlot];

        void* cmo = a.charModelObj;
        void* subObj = eng::CmoModel(cmo);

        // Unequip path: display_id == 0 when the slot is being cleared via the equip hook.
        uint32_t displayId = 0;
        if (a.itemDataPtr)
            displayId = eng::ItemDataDisplayId(a.itemDataPtr);

        EquipLog("--- OnItemSlotChange cmo=0x%p slot=%u idp=0x%p displayId=%u subObj=0x%p",
                 cmo, a.modelSlot, a.itemDataPtr, displayId, subObj);

        if (displayId == 0)
        {
            EquipLog("  unequip: detach+rebuild");
            DetachSlotEntries(cmo, a.modelSlot);
            if (subObj) RebuildAllModels(cmo);
            return;
        }

        // Look up the ItemDisplayInfo record. Calls the native storage lookup directly by address
        // (offsets::itemdisplayinfo::kLookup) rather than through the core's internal
        // wxl::runtime::game::ItemDisplayInfoLookupNative trampoline, which extensions cannot reach
        // (see PORTING_GUIDE.md: "Extensions cannot call core functions directly"). This is a direct
        // call into the client's own already-mapped code -- the same category as an SDK facade
        // reading the fixed-base image -- not a hook, so no HookAttach/original chain is involved.
        // Needs the true native fields, not whatever a weapon-slot override may have substituted for
        // some other display id, same reasoning as PatchWeaponModelByDisplayId above.
        WxlItemDisplayInfo dispRec;
        const bool csvOnly = CsvOnly();
        const bool ok = csvOnly ? true : eng::ItemDisplayInfo(displayId, dispRec);
        const char* modelName1 = nullptr;
        const char* modelName2 = nullptr;
        const char* texName1   = nullptr;
        const char* texName2   = nullptr;
        const char* icon2str   = nullptr;
        if (csvOnly)
        {
            // the DBC's model lists and Icon2 are not read at all: the sidecar row of this display, if any, is all there is
            static bool s_said = false;
            if (!s_said)
            {
                s_said = true;
                EquipLog("  [Equip] CsvOnly=1: the model names, textures and Icon2 of ItemDisplayInfo.dbc are ignored, only WXLItemDisplayModels.csv extends equipment");
            }
        }
        else if (ok)
        {
            modelName1 = dispRec.modelName[0][0]    ? dispRec.modelName[0]    : nullptr;
            modelName2 = dispRec.modelName[1][0]    ? dispRec.modelName[1]    : nullptr;
            texName1   = dispRec.modelTexture[0][0] ? dispRec.modelTexture[0] : nullptr;
            texName2   = dispRec.modelTexture[1][0] ? dispRec.modelTexture[1] : nullptr;
            icon2str   = dispRec.icon2[0]           ? dispRec.icon2           : nullptr;
            EquipLog("  DBC ok: model1='%s' model2='%s' tex1='%s' tex2='%s' icon2ptr=0x%p icon2='%s'",
                     modelName1 ? modelName1 : "(null)", modelName2 ? modelName2 : "(null)",
                     texName1 ? texName1 : "(null)", texName2 ? texName2 : "(null)",
                     static_cast<const void*>(icon2str),
                     (icon2str && reinterpret_cast<uintptr_t>(icon2str) > 0x10000 && *icon2str)
                         ? icon2str : "(empty/invalid)");
        }
        else
        {
            EquipLog("  DBC lookup FAILED (displayId=%u not found)", displayId);
            return;
        }

        // Parse Icon2 attach config (start with defaults from slot config).
        uint32_t attachA_l = cfg.defAttach1, attachA_r = cfg.defAttach1;
        uint32_t attachB_l = cfg.defAttach2, attachB_r = cfg.defAttach2;
        uint32_t icon2flags = 0;
        char customFolder[64] = {};
        bool icon2AttachAExplicit = false;
        bool icon2AttachBExplicit = false;
        // Guard pointer range before dereferencing: a raw integer in g_disp+0x18 could be a
        // small non-null value (GeosetGroup integer) that would AV if dereferenced directly.
        if (icon2str && reinterpret_cast<uintptr_t>(icon2str) > 0x10000
            && *icon2str && (*icon2str == ':' || (*icon2str >= '0' && *icon2str <= '9')))
        {
            icon2AttachAExplicit = Icon2FieldHasValue(icon2str, 0);
            icon2AttachBExplicit = Icon2FieldHasValue(icon2str, 1);
            ParseIcon2(icon2str, &attachA_l, &attachA_r, &attachB_l, &attachB_r,
                       &icon2flags, customFolder, sizeof(customFolder));
        }

        // Use left-side attach values (0x80 sided-slot selection not yet implemented).
        uint32_t attachA = attachA_l;
        uint32_t attachB = attachB_l;

        EquipLog("  attachA=%u attachB=%u icon2flags=0x%X folder='%s'",
                 attachA, attachB, icon2flags, customFolder[0] ? customFolder : "(default)");

        // ChrRaces lookup for race code and gender string.
        uint32_t raceId = eng::CmoRace(cmo);
        char    raceCodeBuf[64] = {};
        int32_t maxRaceId = -1;
        const int raceStatus = eng::RaceClientPrefix(raceId, raceCodeBuf, sizeof(raceCodeBuf), maxRaceId);
        if (raceStatus == 1)
        {
            EquipLog("  raceId=%u out of range [0,%d], bail", raceId, maxRaceId);
            return;
        }
        if (raceStatus == 2)
        {
            EquipLog("  chrRec null for raceId=%u, bail", raceId);
            return;
        }

        // The gender token in object-component file names is a single letter, "M" or "F": the same table the
        // client uses for its own helm paths (s_fileDecorations at 0x00AC46A0 = { "M", "F", "U" }). The old offsets
        // file mislabelled that address "Male"/"Female", which produced names no file has (_Be_Female.mdx).
        static const char* const kGenderStrings[2] = { "M", "F" };
        const char* raceCode  = raceStatus == 0 ? raceCodeBuf : nullptr;
        uint32_t    genderIdx = eng::CmoGender(cmo);
        const char* genderStr = genderIdx < 2 ? kGenderStrings[genderIdx] : nullptr;
        if (!raceCode || !genderStr)
        {
            EquipLog("  raceCode or genderStr null (raceCode=0x%p genderStr=0x%p), bail",
                     static_cast<const void*>(raceCode), static_cast<const void*>(genderStr));
            return;
        }

        EquipLog("  race='%s' gender='%s'", raceCode, genderStr);

        if (!subObj)
        {
            EquipLog("  subObj null, bail");
            return;
        }

        // Remove stale entries for this model slot before adding new ones.
        DetachSlotEntries(cmo, a.modelSlot);

        // Helper: strip optional ":N[,M]" geoset suffix from the model name field.
        auto splitModelName = [](const char* name, char* stemOut, size_t stemSz, GeosetFilter* filterOut)
        {
            *filterOut = {};
            if (!name || !*name) { stemOut[0] = '\0'; return; }
            const char* colon = std::strchr(name, ':');
            if (colon)
            {
                size_t len = static_cast<size_t>(colon - name);
                if (len >= stemSz) len = stemSz - 1;
                std::memcpy(stemOut, name, len);
                stemOut[len] = '\0';
                *filterOut = ParseGeosetFilter(colon + 1);
            }
            else { std::strncpy(stemOut, name, stemSz - 1); stemOut[stemSz - 1] = '\0'; }
        };

        bool rowHasCollection = false;
        bool rowHasNormal = false;
        AnalyzeModelList(modelName1, &rowHasCollection, &rowHasNormal);
        AnalyzeModelList(modelName2, &rowHasCollection, &rowHasNormal);
        const bool mixedCollectionRow = rowHasCollection && rowHasNormal;

        // Effective path flags: collection models always use race+gender; normal models use slot defaults.
        // Icon2 flags 0x2/0x4 can still suppress race/gender regardless.
        auto effectiveFlags = [&](bool isCollection) -> uint32_t
        {
            uint32_t ef = icon2flags;
            if (isCollection && !(ef & 0x40))
            {
                const bool appendsRace = (ef & 0x4) == 0;
                const bool appendsGender = (ef & 0x2) == 0;
                if (appendsRace && appendsGender)
                    ef |= 0x40;
            }
            if (!isCollection)
            {
                const bool forceModelRaceGender =
                    (ef & kFlagForceModelRaceGender) || ((ef & 0x40) && !mixedCollectionRow);
                if (!forceModelRaceGender)
                {
                    if (!cfg.defUseRace)   ef |= 0x4;
                    if (!cfg.defUseGender) ef |= 0x2;
                }
            }
            return ef;
        };

        auto attachForEntry = [](bool isCollection, bool mixedRow, uint32_t columnAttach,
                                 uint32_t defaultAttach, bool explicitAttach) -> uint32_t
        {
            if (mixedRow) return isCollection ? kCollectionAttach : defaultAttach;
            if (isCollection && !explicitAttach) return kCollectionAttach;
            return columnAttach;
        };

        auto addModelList = [&](const char* label, const char* modelList, const char* texList,
                                uint32_t columnAttach, uint32_t defaultAttach, bool explicitAttach)
        {
            bool anyModel = false;
            for (uint32_t idx = 0; idx < 16; ++idx)
            {
                char modelPart[264] = {};
                if (!CopyListPart(modelList, idx, modelPart, sizeof(modelPart))) break;
                if (!modelPart[0]) continue;
                anyModel = true;

                char texPart[264] = {};
                if (!CopyListPart(texList, idx, texPart, sizeof(texPart)))
                    CopyListPart(texList, 0, texPart, sizeof(texPart));

                char stem[264]; GeosetFilter geo;
                splitModelName(modelPart, stem, sizeof(stem), &geo);
                if (!stem[0])
                {
                    EquipLog("  %s[%u]: empty stem after split, skip", label, idx);
                    continue;
                }

                const bool isCollection = geo.count > 0;
                if (!isCollection && !SlotAllowsNormalObjectModel(a.modelSlot))
                {
                    EquipLog("  %s[%u]: normal model '%s' ignored for texture-only slot %u",
                             label, idx, stem, a.modelSlot);
                    continue;
                }

                const uint32_t ef = effectiveFlags(isCollection);
                uint32_t attach = attachForEntry(isCollection, mixedCollectionRow, columnAttach,
                                                 defaultAttach, explicitAttach);
                attach = InferObjectComponentAttach(stem, isCollection, explicitAttach, attach);
                if (isCollection && IsCollectionGloveBodyModel(a.modelSlot, stem))
                    attach = kCollectionAttach;
                if (attach == static_cast<uint32_t>(-1))
                {
                    EquipLog("  %s[%u]: attach==-1, skip", label, idx);
                    continue;
                }

                char modelPath[264];
                const bool modelFound = BuildSlotPathWithSuffixFallback(modelPath, stem, raceCode, genderStr, ef,
                                                                        cfg.folder, isCollection, customFolder, label);

                char texPath[264] = {};
                if (texPart[0])
                    BuildTexPath(texPath, sizeof(texPath), texPart, raceCode, genderStr,
                                 ef, cfg.folder, isCollection, customFolder, stem);

                char matTexSpec[2048] = {};
                const uint32_t modelColumn = (label && label[1] == '1') ? 0u : 1u;
                BuildMaterialPatchSpecArmor(matTexSpec, sizeof(matTexSpec), displayId,
                                            modelColumn, idx, stem, raceCode, genderStr,
                                            cfg.folder, isCollection, customFolder, stem);

                EquipLog("  %s[%u]: attach=%u path='%s' tex='%s' mat='%s' geoCount=%u",
                         label, idx, attach, modelPath, texPath[0] ? texPath : "(none)",
                         matTexSpec, geo.count);

                AttachEntry e = {};
                e.equipSlot = a.modelSlot;
                e.attachId  = attach;
                e.subObj    = subObj;
                e.displayId = displayId;
                std::memcpy(e.keyBuf, modelPath, sizeof(e.keyBuf));
                std::memcpy(e.texBuf, texPath,   sizeof(e.texBuf));
                std::memcpy(e.matTexBuf, matTexSpec, sizeof(e.matTexBuf));
                e.geoFilter = geo;
                e.suffixNotFound = !modelFound;
                e.direct = WantsDirect(e);
                if (e.direct && !e.suffixNotFound && !ModelFileExists(e.keyBuf)) e.suffixNotFound = true;
                if (isCollection && mixedCollectionRow)
                    e.mergeKey = ((a.modelSlot + 1) << 16) |
                                 ((label && label[1] == '1' ? 1u : 2u) << 8) |
                                 (idx & 0xFFu);
                if (e.mergeKey)
                    EquipLog("  %s[%u]: isolated collection mergeKey=0x%X", label, idx, e.mergeKey);
                g_attached[cmo].push_back(e);
            }

            if (!anyModel) EquipLog("  %s: no model name, skip", label);
        };

        auto addSidecarModels = [&]() -> bool
        {
            LoadSidecarModels();
            auto it = g_sidecarModels.find(displayId);
            if (it == g_sidecarModels.end() || it->second.empty()) return false;

            bool added = false;
            uint32_t sidecarIndex = 0;
            for (const SidecarModelEntry& sc : it->second)
            {
                // The Slot column of WXLItemDisplayModels.csv is NOT a filter any more: every row of the display id is used for
                // whatever slot the item is equipped in (sc.modelSlot is parsed only to be shown in the log below). A display id
                // is bound to one slot by the item that uses it, so the column added nothing but a way to hide a row by
                // writing the wrong slot ("no sidecar row" for displayId 71055 filed under Chest, requested as Pants).

                uint32_t attach = sc.attachId;
                if (attach == static_cast<uint32_t>(-1))
                    attach = cfg.defAttach1;
                if (attach == static_cast<uint32_t>(-1))
                    continue;

                const bool isCollectionPath =
                    (sc.folder[0] && StartsWithCI(sc.folder, "Collections")) ||
                    sc.geoFilter.count > 0 ||
                    StartsWithCI(sc.model, "collections_");
                if (isCollectionPath && IsCollectionGloveBodyModel(a.modelSlot, sc.model))
                    attach = kCollectionAttach;
                if (!isCollectionPath && !SlotAllowsNormalObjectModel(a.modelSlot))
                {
                    EquipLog("  SC[%u]: normal model '%s' ignored for texture-only slot %u",
                             sidecarIndex, sc.model, a.modelSlot);
                    ++sidecarIndex;
                    continue;
                }
                const uint32_t modelFlags =
                    (sc.modelFlags == 0xffffffffu) ? effectiveFlags(isCollectionPath) : sc.modelFlags;
                const uint32_t textureFlags =
                    (sc.textureFlags == 0xffffffffu) ? effectiveFlags(isCollectionPath) : sc.textureFlags;

                char modelPath[264];
                const bool modelFound = BuildSlotPathWithSuffixFallback(modelPath, sc.model, raceCode, genderStr, modelFlags,
                                                                        cfg.folder, isCollectionPath,
                                                                        sc.folder[0] ? sc.folder : nullptr, "SC");

                char texPath[264] = {};
                if (sc.texture[0])
                    BuildTexPath(texPath, sizeof(texPath), sc.texture, raceCode, genderStr,
                                 textureFlags, cfg.folder, isCollectionPath,
                                 sc.folder[0] ? sc.folder : nullptr, sc.model);

                char matTexSpec[2048] = {};
                BuildMaterialPatchSpecArmor(matTexSpec, sizeof(matTexSpec), displayId,
                                            static_cast<uint32_t>(-1), sidecarIndex, sc.model,
                                            raceCode, genderStr, cfg.folder, isCollectionPath,
                                            sc.folder[0] ? sc.folder : nullptr, sc.model);

                EquipLog("  SC[%u]: attach=%u path='%s' tex='%s' mat='%s' geoCount=%u slot=%u",
                         sidecarIndex, attach, modelPath, texPath[0] ? texPath : "(none)",
                         matTexSpec, sc.geoFilter.count, sc.modelSlot);

                AttachEntry e = {};
                e.equipSlot = a.modelSlot;
                e.attachId  = attach;
                e.subObj    = subObj;
                e.displayId = displayId;
                std::memcpy(e.keyBuf, modelPath, sizeof(e.keyBuf));
                std::memcpy(e.texBuf, texPath,   sizeof(e.texBuf));
                std::memcpy(e.matTexBuf, matTexSpec, sizeof(e.matTexBuf));
                e.geoFilter = sc.geoFilter;
                e.suffixNotFound = !modelFound;
                e.direct = WantsDirect(e);
                if (e.direct && !e.suffixNotFound && !ModelFileExists(e.keyBuf)) e.suffixNotFound = true;
                g_attached[cmo].push_back(e);
                added = true;
                ++sidecarIndex;
            }

            if (added)
                EquipLog("  sidecar used for displayId=%u, DBC model lists skipped", displayId);
            return added;
        };

        if (!addSidecarModels())
        {
            if (csvOnly)
                EquipLog("  CsvOnly: no sidecar row for displayId=%u (slot %u): nothing is added", displayId, a.modelSlot);
            else
            {
                addModelList("M1", modelName1, texName1, attachA, cfg.defAttach1, icon2AttachAExplicit);
                addModelList("M2", modelName2, texName2, attachB, cfg.defAttach2, icon2AttachBExplicit);
            }
        }

        EquipLog("  calling RebuildAllModels");
        RebuildAllModels(cmo);
    }

    void EquipExtension::OnItemSlotClear(const ev::ItemSlotClearArgs& a)
    {
        // DIAG (temporary -- weapon mainhand/offhand investigation): see OnItemSlotChange's
        // matching comment. equipSlotWow here is the WoW slot index directly (15/16/17 for
        // weapons), not yet translated through kEquipToModelSlot.
        EquipLog("[DIAG seq=%u tick=%u] OnItemSlotClear ENTRY cmo=0x%p equipSlotWow=%u",
                 NextDiagSeq(), GetTickCount(), a.charModelObj, a.equipSlotWow);

        if (a.equipSlotWow >= 19) return;
        uint32_t modelSlot = kEquipToModelSlot[a.equipSlotWow];
        if (modelSlot == static_cast<uint32_t>(-1)) return;

        void* cmo = a.charModelObj;

        DetachSlotEntries(cmo, modelSlot);

        void* subObj = eng::CmoModel(cmo);
        if (subObj) RebuildAllModels(cmo);
    }

    void EquipExtension::OnM2PerFrameUpdate(const ev::M2PerFrameUpdateArgs& a)
    {
        void* renderCtx = a.renderCtx;

        // The weapon owner28 retry sweep that used to run here is gone -- it only ever existed to
        // backfill owner28 for the old PatchWeaponModelByDisplayId forced-race/gender path
        // (g_weaponAttached), both removed now that WeaponExtension handles weapon models at the
        // data level with no per-wearer race/gender resolution at all.

        if (g_attached.empty()) return;

        // Purge dead CMOs: cmo->sceneNode is zeroed when WoW frees the character model object.
        // Without purging, a stale entry can mistakenly match a reused CMO address.
        for (auto it = g_attached.begin(); it != g_attached.end(); )
        {
            void* sub = eng::CmoModel(it->first);
            if (!sub)
            {
                void* deadCmo = it->first;
                VPathEvictCmo(deadCmo);
                it = g_attached.erase(it);
            }
            else      ++it;
        }
        if (g_attached.empty()) return;

        // Character-model PerFrame sweep: fires when the character's sceneNode is the current
        // renderCtx. Two responsibilities:
        //   1. Pending-attach rebuild (entries with null renderCtx).
        //   2. Per-frame bone copy driven from the character model itself.
        // Driving bone copy here guarantees it runs every frame regardless of whether the
        // collection model's own PerFrame has fired yet, avoiding the race where collBuf is
        // null on the collection model's first PerFrame and the entry's renderCtx changes
        // before collBuf becomes non-null.
        for (auto& [cmo, entries] : g_attached)
        {
            void* sceneNode = eng::CmoModel(cmo);
            if (sceneNode != renderCtx) continue;

            bool hasPending = false;
            for (const auto& e : entries)
                if (!e.renderCtx) { hasPending = true; break; }
            if (hasPending) { RebuildAllModels(cmo); return; }

            // charBuf: character bone palette. Valid when the character model is rendering.
            auto* charBuf = reinterpret_cast<uint8_t*>(
                eng::ModelBonePalette(renderCtx));
            if (charBuf)
            {
                for (auto& entry : entries)
                {
                    if (!NeedsManualBoneRemap(entry)) continue;
                    if (!entry.renderCtx || entry.boneRemap.count == 0) continue;
                    auto* collBuf = reinterpret_cast<uint8_t*>(
                        eng::ModelBonePalette(entry.renderCtx));
                    if (!collBuf) continue;
                    if (!entry.charSweepApplied)
                    {
                        uint32_t charInitF = eng::ModelFlags(renderCtx);
                        uint32_t collInitF = eng::ModelFlags(entry.renderCtx);
                        EquipLog("  CharSweep(bone): rctx=0x%p charInitFlags=0x%X collBuf=0x%p collInitFlags=0x%X -> APPLYING",
                                 entry.renderCtx, charInitF, static_cast<void*>(collBuf), collInitF);
                        entry.charSweepApplied = true;
                    }
                    const BoneRemap& remap = entry.boneRemap;
                    const uint32_t collBoneCount = RenderCtxBoneCountGuarded(entry.renderCtx);
                    const uint32_t charBoneCount = RenderCtxBoneCountGuarded(renderCtx);
                    if (!CopyRemappedBonesGuarded(collBuf, collBoneCount, charBuf, charBoneCount,
                                                  remap, entry.renderCtx, renderCtx))
                    {
                        EquipLog("  CharSweep(bone): guarded copy failed rctx=0x%p count=%u",
                                 entry.renderCtx, (uint32_t)remap.count);
                        entry.boneRemap = {};
                        entry.renderCtx = nullptr;
                    }
                }
            }

            // Animation sync: independent of charBuf above (a bone-palette pointer isn't needed to
            // read/push a sequence id), so this runs even on a frame where the bone-copy sweep
            // itself was skipped. Covers Collections overlays plus shoulder/waist/head accessories
            // (see IsAnimSyncEligible) -- each such entry carries its own separate M2 instance and
            // its own animation set, so this is a same-seqId push, not a bone/pose copy.
            for (auto& entry : entries)
            {
                if (!IsAnimSyncEligible(entry) || !entry.renderCtx) continue;
                SyncCollectionSequence(entry, renderCtx);
            }
            return;
        }

        for (auto& [cmo, entries] : g_attached)
        {
            for (auto& entry : entries)
            {
                if (entry.renderCtx != renderCtx) continue;

                // Liveness check: DetachSlot zeroes the model pointer (render_ctx+0x2c) without
                // freeing the render_ctx allocation. If evicted (by vanilla slot handlers sharing
                // the same attach point), re-attach immediately.
                void* m2Live = eng::ModelShared(renderCtx);
                if (!m2Live)
                {
                    // Use owner28 (scene-node's back-pointer to its owning CMO) for GetRenderCtx,
                    // not the slot-dispatch 'cmo'. See RebuildAllModels for the full explanation.
                    void* owner28 = eng::ModelScene(entry.subObj);
                    if (owner28 && entry.keyBuf[0])
                    {
                        // SafeGetRenderCtx guards against dangling hash-table buckets (same
                        // root cause as the RebuildAllModels equip crash — see that function).
                        const char* pfKey = entry.mangledKeyBuf[0] ? entry.mangledKeyBuf : entry.keyBuf;
                        void* rctx = SafeGetRenderCtx(owner28, pfKey);
                        if (rctx)
                        {
                            if (entry.texBuf[0])
                            {
                                void* tex = SafeLoadResourceOrFallback(entry.texBuf, 0,
                                                                        entry.attachId, "PerFrameReattach");
                                if (!tex)
                                {
                                    EquipLog("  PerFrame reattach texture load failed '%s' (fallback also failed), skip", entry.texBuf);
                                    for (auto& e2 : entries)
                                        if (e2.renderCtx == renderCtx) e2.renderCtx = nullptr;
                                    eng::ReleaseRenderCtx(rctx);
                                    continue;
                                }
                                else
                                {
                                    eng::BindTexSlot(rctx, tex);
                                    // Keep the texture handle alive for the attached render context.
                                }
                            }
                            if (entry.direct) ApplyDirectAppearance(rctx, entries, entry, "PerFrameReattach");
                            eng::AttachToScene(rctx, entry.subObj, entry.attachId, IsCollectionEntry(entry));
                            for (auto& e2 : entries)
                                if (e2.renderCtx == renderCtx) e2.renderCtx = rctx;
                            eng::ReleaseRenderCtx(rctx);
                        }
                        else
                        {
                            for (auto& e2 : entries)
                                if (e2.renderCtx == renderCtx) e2.renderCtx = nullptr;
                        }
                    }
                    else
                    {
                        for (auto& e2 : entries)
                            if (e2.renderCtx == renderCtx) e2.renderCtx = nullptr;
                    }
                    return;
                }

                // Bone matrix copy via 3-pass remap table.
                // charCtx is the character's render_ctx (= cmo->sceneNode = the outer frame call).
                // The collection M2's bone buffer is overwritten with corresponding char matrices.
                if (!IsCollectionEntry(entry)) return;
                // A remap that was never built, attempted before the models were parsed, or reset after a stale-pair
                // rejection (resolved == false) must reach the retry below; only a settled empty remap ends here.
                if (entry.boneRemap.count == 0 && entry.boneRemap.resolved) return;
                void* charCtx = eng::CmoModel(cmo);
                if (charCtx && charCtx != renderCtx)
                {
                    BoneRemap& remap = entry.boneRemap;
                    // Retry if: (a) never built (count=0), or (b) all entries are 0xFF.
                    // Case (b) occurs when Phase3 runs while charBase is uninitialized:
                    // the function throws inside a pass, __except catches it and returns
                    // count=N/all-0xFF. Phase3's propagation doesn't overwrite it on
                    // subsequent rebuilds because the count != 0 guard prevents updates.
                    bool remapBroken = (remap.count == 0);
                    if (!remapBroken && remap.count > 0)
                    {
                        bool allFF = true;
                        for (uint32_t bi = 0; allFF && bi < remap.count; ++bi)
                            allFF = (remap.collToChar[bi] == 0xFF);
                        remapBroken = allFF;
                    }
                    if (remapBroken)
                    {
                        BoneRemap tryRemap = BuildBoneRemapGuarded(renderCtx, charCtx);
                        if (tryRemap.resolved)
                        {
                            // Adopt a build made against fully parsed models: either it matched something, or it
                            // settled on "nothing matches" (count==0, resolved) which stops further retries.
                            bool hasMatch = false;
                            for (uint32_t bi = 0; !hasMatch && bi < tryRemap.count; ++bi)
                                hasMatch = (tryRemap.collToChar[bi] != 0xFF);
                            if (hasMatch || tryRemap.count == 0)
                            {
                                remap = tryRemap;
                                // Propagate to ALL entries sharing this renderCtx — not just
                                // count==0 ones, since they may be stuck with the broken remap.
                                for (auto& e2 : entries)
                                    if (e2.renderCtx == renderCtx)
                                        e2.boneRemap = tryRemap;
                                uint32_t xff2 = 0;
                                for (uint32_t bi = 0; bi < tryRemap.count; ++bi)
                                    if (tryRemap.collToChar[bi] == 0xFF) ++xff2;
                                EquipLog("  PerFrame[retry-ok] rctx=0x%p count=%u xff=%u"
                                         " map0-7=[%u %u %u %u %u %u %u %u]",
                                         renderCtx, (uint32_t)tryRemap.count, xff2,
                                         tryRemap.count>0 ? (uint32_t)tryRemap.collToChar[0] : 255u,
                                         tryRemap.count>1 ? (uint32_t)tryRemap.collToChar[1] : 255u,
                                         tryRemap.count>2 ? (uint32_t)tryRemap.collToChar[2] : 255u,
                                         tryRemap.count>3 ? (uint32_t)tryRemap.collToChar[3] : 255u,
                                         tryRemap.count>4 ? (uint32_t)tryRemap.collToChar[4] : 255u,
                                         tryRemap.count>5 ? (uint32_t)tryRemap.collToChar[5] : 255u,
                                         tryRemap.count>6 ? (uint32_t)tryRemap.collToChar[6] : 255u,
                                         tryRemap.count>7 ? (uint32_t)tryRemap.collToChar[7] : 255u);
                            }
                        }
                    }

                    if (remap.count == 0)
                    {
                        entry.perFrameLogged = true;
                        return;
                    }

                    auto* charBuf = reinterpret_cast<uint8_t*>(
                        eng::ModelBonePalette(charCtx));
                    auto* collBuf = reinterpret_cast<uint8_t*>(
                        eng::ModelBonePalette(renderCtx));

                    if (!entry.perFrameLogged)
                    {
                        uint32_t collInitF = eng::ModelFlags(renderCtx);
                        uint32_t xff = 0;
                        for (uint32_t bi = 0; bi < remap.count; ++bi)
                            if (remap.collToChar[bi] == 0xFF) ++xff;
                        EquipLog("  PerFrame[first] rctx=0x%p flags=0x%X remap.count=%u xff=%u"
                                 " map0-7=[%u %u %u %u %u %u %u %u]"
                                 " charBuf=0x%p collBuf=0x%p",
                                 renderCtx, collInitF, (uint32_t)remap.count, xff,
                                 remap.count>0 ? (uint32_t)remap.collToChar[0] : 255u,
                                 remap.count>1 ? (uint32_t)remap.collToChar[1] : 255u,
                                 remap.count>2 ? (uint32_t)remap.collToChar[2] : 255u,
                                 remap.count>3 ? (uint32_t)remap.collToChar[3] : 255u,
                                 remap.count>4 ? (uint32_t)remap.collToChar[4] : 255u,
                                 remap.count>5 ? (uint32_t)remap.collToChar[5] : 255u,
                                 remap.count>6 ? (uint32_t)remap.collToChar[6] : 255u,
                                 remap.count>7 ? (uint32_t)remap.collToChar[7] : 255u,
                                 static_cast<void*>(charBuf), static_cast<void*>(collBuf));
                    }

                    if (charBuf && collBuf)
                    {
                        const uint32_t collBoneCount = RenderCtxBoneCountGuarded(renderCtx);
                        const uint32_t charBoneCount = RenderCtxBoneCountGuarded(charCtx);
                        if (!CopyRemappedBonesGuarded(collBuf, collBoneCount, charBuf, charBoneCount,
                                                      remap, renderCtx, charCtx))
                        {
                            EquipLog("  PerFrame(copy): guarded copy failed rctx=0x%p count=%u",
                                     renderCtx, (uint32_t)remap.count);
                            entry.boneRemap = {};
                            entry.renderCtx = nullptr;
                        }
                    }
                }

                entry.perFrameLogged = true;
                return;
            }
        }
    }

    void EquipExtension::OnM2SkinFinalize(const ev::M2SkinFinalizeArgs& a)
    {
        void* model = a.model;
        if (!model || g_attached.empty()) return;

        // Primary path: match by renderCtx → model pointer. Reliable for async loads where
        // entry.renderCtx is set by Phase1 before kFinalizeSkin fires.
        for (auto& [cmo, entries] : g_attached)
        {
            for (auto& entry : entries)
            {
                if (!entry.renderCtx || !NeedsManualBoneRemap(entry)) continue;
                void* entryModel = eng::ModelShared(entry.renderCtx);
                if (entryModel != model) continue;

                GeosetFilter merged = {};
                for (auto& e2 : entries)
                {
                    if (e2.renderCtx != entry.renderCtx) continue;
                    for (uint32_t fi = 0; fi < e2.geoFilter.count && merged.count < 16; ++fi)
                    {
                        bool dup = false;
                        for (uint32_t fj = 0; fj < merged.count; ++fj)
                            if (merged.ids[fj] == e2.geoFilter.ids[fi]) { dup = true; break; }
                        if (!dup) merged.ids[merged.count++] = e2.geoFilter.ids[fi];
                    }
                }


                    auto* skin = eng::SharedSkin(model);
                    EquipLog("  OnM2SkinFinalize(primary): model=0x%p skin=0x%p merged.count=%u ids=[%u %u %u %u]",
                             model, static_cast<void*>(skin), merged.count,
                             merged.count > 0 ? merged.ids[0] : 0,
                             merged.count > 1 ? merged.ids[1] : 0,
                             merged.count > 2 ? merged.ids[2] : 0,
                             merged.count > 3 ? merged.ids[3] : 0);
                    // A direct entry never touches the shared skin: its geosets are per-instance (ApplyDirectAppearance).
                    if (skin && !entry.direct) ApplyRawTriFilter(skin, merged);


                // Bone remap: apply immediately on async load completion.
                // OnM2SkinFinalize is the earliest moment entry.renderCtx is valid and the
                // collection model is parsed. PerFrame retries if collBuf is still null here.
                void* charCtx = eng::CmoModel(cmo);
                if (charCtx && charCtx != entry.renderCtx)
                {
                    if (entry.boneRemap.count == 0 && !entry.boneRemap.resolved)
                    {
                        BoneRemap tryRemap = BuildBoneRemapGuarded(entry.renderCtx, charCtx);
                        if (tryRemap.resolved)
                        {
                            for (auto& e2 : entries)
                                if (e2.renderCtx == entry.renderCtx) e2.boneRemap = tryRemap;
                        }
                    }
                    const BoneRemap& remap = entry.boneRemap;
                    if (remap.count > 0)
                    {
                        auto* charBuf = reinterpret_cast<uint8_t*>(eng::ModelBonePalette(charCtx));
                        auto* collBuf = reinterpret_cast<uint8_t*>(eng::ModelBonePalette(entry.renderCtx));
                        EquipLog("  OnM2SkinFinalize(bone): charCtx=0x%p charBuf=0x%p collBuf=0x%p count=%u -> %s",
                             charCtx, static_cast<void*>(charBuf), static_cast<void*>(collBuf),
                             (uint32_t)remap.count,
                             (charBuf && collBuf) ? "APPLIED" : "DEFERRED-to-PerFrame");
                    if (charBuf && collBuf)
                        {
                            const uint32_t collBoneCount = RenderCtxBoneCountGuarded(entry.renderCtx);
                            const uint32_t charBoneCount = RenderCtxBoneCountGuarded(charCtx);
                            if (!CopyRemappedBonesGuarded(collBuf, collBoneCount, charBuf, charBoneCount,
                                                          remap, entry.renderCtx, charCtx))
                            {
                                EquipLog("  OnM2SkinFinalize(copy): guarded copy failed rctx=0x%p count=%u",
                                         entry.renderCtx, (uint32_t)remap.count);
                                entry.boneRemap = {};
                                entry.renderCtx = nullptr;
                            }
                        }
                    }
                }
                return;
            }
        }

        // Fallback path: virtual-path models load SYNCHRONOUSLY inside Phase1's GetRenderCtx
        // (in-process VirtualProvide has no IPC delay), so kFinalizeSkin fires before Phase1
        // sets entry.renderCtx. Match by model path stem (kOffModelPathStem = inline char buf
        // at model+0x3C, set by kInit from the M2 file's internal name = the real path stem).
        if (!g_currentRebuildCmo) return;
        auto it2 = g_attached.find(g_currentRebuildCmo);
        if (it2 == g_attached.end()) return;

        __try
        {
            const char* modelStem = eng::SharedPath(model);
            // Sanity-check: first char must be printable ASCII (path starts with 'I' for
            // Item\... paths). Garbage pointers or uninitialised memory fail this check.
            if (!modelStem || static_cast<unsigned char>(modelStem[0]) < 0x20
                           || static_cast<unsigned char>(modelStem[0]) > 0x7E)
                return;

            EquipLog("  OnM2SkinFinalize(fallback) cmo=0x%p modelStem='%.80s'",
                     g_currentRebuildCmo, modelStem);

            GeosetFilter merged = {};
            bool found = false;
            for (auto& entry : it2->second)
            {
                if (entry.geoFilter.count == 0 || entry.renderCtx || entry.direct) continue;
                // modelStem (model+0x3C) may be a full path or just a filename stem, and may
                // differ in case from keyBuf (DBC uses mixed case; host files are lowercase).
                // Extract filename part from both sides, strip any extension, compare ignoring case.
                const char* msBase = modelStem;
                for (const char* p = modelStem; *p; ++p)
                    if (*p == '\\' || *p == '/') msBase = p + 1;
                const char* msDot = nullptr;
                for (const char* p = msBase; *p; ++p) if (*p == '.') msDot = p;
                size_t msLen = msDot ? static_cast<size_t>(msDot - msBase) : std::strlen(msBase);

                const char* fileBase = entry.keyBuf;
                for (const char* p = entry.keyBuf; *p; ++p)
                    if (*p == '\\' || *p == '/') fileBase = p + 1;
                const char* lastDot = nullptr;
                for (const char* p = fileBase; *p; ++p) if (*p == '.') lastDot = p;
                size_t stemLen = lastDot ? static_cast<size_t>(lastDot - fileBase)
                                         : std::strlen(fileBase);
                if (msLen != stemLen) continue;
                if (_strnicmp(msBase, fileBase, stemLen) != 0) continue;

                found = true;
                for (uint32_t fi = 0; fi < entry.geoFilter.count && merged.count < 16; ++fi)
                {
                    bool dup = false;
                    for (uint32_t fj = 0; fj < merged.count; ++fj)
                        if (merged.ids[fj] == entry.geoFilter.ids[fi]) { dup = true; break; }
                    if (!dup) merged.ids[merged.count++] = entry.geoFilter.ids[fi];
                }
            }

            if (found)
            {
                auto* skin = eng::SharedSkin(model);
                EquipLog("  OnM2SkinFinalize(fallback): skin=0x%p merged.count=%u ids=[%u %u %u %u]",
                         static_cast<void*>(skin), merged.count,
                         merged.count > 0 ? merged.ids[0] : 0,
                         merged.count > 1 ? merged.ids[1] : 0,
                         merged.count > 2 ? merged.ids[2] : 0,
                         merged.count > 3 ? merged.ids[3] : 0);
                if (skin) ApplyRawTriFilter(skin, merged);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // ─── OnBuildBonePalette ───────────────────────────────────────────────────────
    // Re-apply the character remap after the engine's native palette build. ModelFrame clones do not fire
    // equip-slot events, but preserve the shared collection/character model pair, so handle those too.
    void EquipExtension::OnBuildBonePalette(const ev::BuildBonePaletteArgs& a)
    {
        if (!a.renderCtx) return;

        // Offhand weapon render-time auto-mirror -- independent of, and runs regardless of, the
        // armor bone-remap feature below (a bare weapon-only equip can hit this with g_attached
        // completely empty). The native BuildBonePalette call has already run by the time this
        // event fires (see BuildBonePaletteDetour), so a.renderCtx's palette is freshly populated
        // and safe to mirror in place right now, every frame this instance renders.
        if (!g_offhandMirrorBySubObj.empty())
        {
            for (auto& [subObj, state] : g_offhandMirrorBySubObj)
            {
                const int idx = (a.renderCtx == state.rctx[0]) ? 0 : (a.renderCtx == state.rctx[1]) ? 1 : -1;
                if (idx >= 0)
                {
                    uint32_t stamp = 0;
                    if (PaletteBuiltThisFrameGuarded(a.renderCtx, stamp) && state.lastStamp[idx] != stamp)
                    {
                        ApplyOffhandAutoMirrorGuarded(a.renderCtx);
                        state.lastStamp[idx] = stamp;
                    }
                    break;
                }
            }
        }

        if (g_attached.empty()) return;
        void* renderCtx = a.renderCtx;
        void* childModel = eng::ModelShared(renderCtx);
        AttachEntry* cloneCandidate = nullptr;
        void* clonePoseSource = nullptr;

        // Handle exact tracked instances immediately while remembering at most one validated
        // ModelFrame clone candidate. This keeps the hot callback to one g_attached traversal.
        for (auto& [cmo, entries] : g_attached)
        {
            void* charRctx = eng::CmoModel(cmo);

            for (auto& entry : entries)
            {
                if (!NeedsManualBoneRemap(entry)) continue;

                if (entry.renderCtx != renderCtx)
                {
                    if (!cloneCandidate && childModel &&
                        BoneRemapHasMatch(entry.boneRemap) &&
                        entry.boneRemap.collectionModel == childModel &&
                        entry.boneRemap.characterModel)
                    {
                        void* candidateSource = FindAncestorWithModelGuarded(
                            renderCtx, entry.boneRemap.characterModel);
                        if (candidateSource)
                        {
                            cloneCandidate = &entry;
                            clonePoseSource = candidateSource;
                        }
                    }
                    continue;
                }

                // The native parent is authoritative after attachment. Resolve by model identity
                // so a mounted character is selected instead of an outer vehicle/root instance.
                void* poseSource = FindAncestorWithModelGuarded(
                    renderCtx, entry.boneRemap.characterModel);
                if (!poseSource) poseSource = NativeParentGuarded(renderCtx);
                if (!poseSource) poseSource = charRctx;
                if (!poseSource || poseSource == renderCtx) return;

                if (!BoneRemapMatchesContextsGuarded(
                        entry.boneRemap, renderCtx, poseSource))
                {
                    BoneRemap rebuilt = BuildBoneRemapGuarded(renderCtx, poseSource);
                    if (!BoneRemapHasMatch(rebuilt)) return;
                    for (auto& sibling : entries)
                        if (sibling.renderCtx == renderCtx) sibling.boneRemap = rebuilt;
                }

                const BoneRemap& remap = entry.boneRemap;
                auto* charBuf = reinterpret_cast<uint8_t*>(eng::ModelBonePalette(poseSource));
                auto* collBuf = reinterpret_cast<uint8_t*>(
                    eng::ModelBonePalette(renderCtx));
                if (!charBuf || !collBuf) return;

                if (!entry.bbpLogDone)
                {
                    uint32_t initF = eng::ModelFlags(renderCtx);
                    uint32_t xff = 0;
                    for (uint32_t bi = 0; bi < remap.count; ++bi)
                        if (remap.collToChar[bi] == 0xFF) ++xff;
                    EquipLog("  OnBBP[first] collRctx=0x%p cmoParent=0x%p nativeSource=0x%p"
                             " initF=0x%X count=%u xff=%u"
                             " map0-7=[%u %u %u %u %u %u %u %u]",
                             renderCtx, charRctx, poseSource,
                             initF, (uint32_t)remap.count, xff,
                             remap.count>0 ? (uint32_t)remap.collToChar[0] : 255u,
                             remap.count>1 ? (uint32_t)remap.collToChar[1] : 255u,
                             remap.count>2 ? (uint32_t)remap.collToChar[2] : 255u,
                             remap.count>3 ? (uint32_t)remap.collToChar[3] : 255u,
                             remap.count>4 ? (uint32_t)remap.collToChar[4] : 255u,
                             remap.count>5 ? (uint32_t)remap.collToChar[5] : 255u,
                             remap.count>6 ? (uint32_t)remap.collToChar[6] : 255u,
                             remap.count>7 ? (uint32_t)remap.collToChar[7] : 255u);
                    entry.bbpLogDone = true;
                }

                const uint32_t collBoneCount = RenderCtxBoneCountGuarded(renderCtx);
                const uint32_t charBoneCount = RenderCtxBoneCountGuarded(poseSource);
                if (!CopyRemappedBonesGuarded(collBuf, collBoneCount,
                                              charBuf, charBoneCount, remap,
                                              renderCtx, poseSource))
                {
                    EquipLog("  OnBBP(copy): guarded copy failed rctx=0x%p count=%u",
                             renderCtx, (uint32_t)remap.count);
                    const bool staleDestination =
                        eng::ModelShared(renderCtx) != remap.collectionModel;
                    for (auto& sibling : entries)
                    {
                        if (sibling.renderCtx != renderCtx) continue;
                        sibling.boneRemap = {};
                        if (staleDestination) sibling.renderCtx = nullptr;
                    }
                }
                return; // renderCtx is unique per (keyBuf,attachId,texBuf) group; one copy suffices
            }
        }

        // CharacterModelFrame/PlayerModel duplicates the complete character M2 tree. Those clone
        // children never pass through CharModelSlotDispatch and therefore have new renderCtx
        // pointers absent from g_attached. DuplicateModel does preserve both shared model pointers,
        // so the (collection model, character ancestor model) pair safely identifies the clone.
        if (!cloneCandidate || !clonePoseSource) return;
        const BoneRemap& remap = cloneCandidate->boneRemap;
        auto* charBuf = reinterpret_cast<uint8_t*>(eng::ModelBonePalette(clonePoseSource));
        auto* collBuf = reinterpret_cast<uint8_t*>(eng::ModelBonePalette(renderCtx));
        if (!charBuf || !collBuf) return;

        const uint32_t collBoneCount = RenderCtxBoneCountGuarded(renderCtx);
        const uint32_t charBoneCount = RenderCtxBoneCountGuarded(clonePoseSource);
        if (!CopyRemappedBonesGuarded(collBuf, collBoneCount,
                                      charBuf, charBoneCount, remap,
                                      renderCtx, clonePoseSource))
            return;

        if (!cloneCandidate->cloneBbpLogDone)
        {
            EquipLog("  OnBBP[clone] collRctx=0x%p source=0x%p collModel=0x%p"
                     " charModel=0x%p count=%u",
                     renderCtx, clonePoseSource, remap.collectionModel,
                     remap.characterModel, (uint32_t)remap.count);
            cloneCandidate->cloneBbpLogDone = true;
        }
    }
    // ─── Constructor ──────────────────────────────────────────────────────────────

    EquipExtension::EquipExtension()
    {
        if (GetFileAttributesA("WarcraftXL_equip-extension.disable") != INVALID_FILE_ATTRIBUTES)
        {
//    api->Log(WXL_LOG_WARN, "equip-extension", "disabled by client flag");
    return;
        }
        on<&EquipExtension::OnItemSlotChange>(ev::Event::OnItemSlotChange);
        on<&EquipExtension::OnItemSlotClear>(ev::Event::OnItemSlotClear);
        on<&EquipExtension::OnHandItemAttached>(ev::Event::OnHandItemAttached);
        on<&EquipExtension::OnM2SkinFinalize>(ev::Event::OnM2SkinFinalize);
        on<&EquipExtension::OnM2PerFrameUpdate>(ev::Event::OnM2PerFrameUpdate);
        on<&EquipExtension::OnBuildBonePalette>(ev::Event::OnBuildBonePalette);
        on<&EquipExtension::OnModelLoadPre>(ev::Event::OnModelLoadPre);
        // OnWeaponVisualChange / OnItemDisplayLookup are no longer subscribed here -- weapon model
        // resolution moved to WeaponExtension, which patches ItemModelData.dbc at the data level
        // instead. Nothing subscribes to either event any more: with the virtual path named
        // directly in the data, the native loader never needs a live substitution hook to catch.
        g_equipInstance = this;
    }

    // OLD: file-scope self-registering global (constructed at DLL load, before EventScript::Bind
    // could ever have run). Construction now happens inside WXL_Load(), below, after Bind() --
    // see PORTING_GUIDE.md Step 9.

    // A held item was attached or removed. Only the offhand needs work here: everything else the client attaches
    // from the record (or from the resolver below) is already correct.
    // [Weapons] RenderMode=Direct: AddHandItem attached the REAL model (the resolver above answered its file name). What the baked path
    // writes into a copy, this puts on the instance: the sidecar's texture rows per declared type (ReplaceTexture) and its geoset filter
    // (per-instance section visibility). Returns false when the display is not a direct one, so the baked handlers run as before.
    static bool ApplyDirectWeapon(const ev::HandItemAttachedArgs& a)
    {
        constexpr uint32_t kInvSlotOffHand = 16;
        constexpr int32_t  kAttachHandLeft = 2;

        WxlWeaponDirectSpec spec;
        if (!wxl::scripts::weaponextension::WeaponGetDirectSpec(a.displayId, a.invSlot, &spec)) return false;

        // Forget whatever this character's off-hand point was flagged for (same rule as HandleOffhandWeaponOverride): an old
        // instance address may be recycled for an unrelated model.
        if (a.invSlot == kInvSlotOffHand)
        {
            const auto it = g_offhandMirrorBySubObj.find(a.model);
            if (it != g_offhandMirrorBySubObj.end()) { it->second.rctx[0] = nullptr; it->second.rctx[1] = nullptr; }
        }

        void* rctx = FindAttachedChildByNameGuarded(a.model, static_cast<uint32_t>(a.attachLink), spec.modelPath);
        if (!rctx)
        {
            EquipLog("  ApplyDirectWeapon: displayId=%u slot=%u: no attached instance of '%s' at attach point %d", a.displayId,
                     a.invSlot, spec.modelPath, a.attachLink);
            return true; // the real model was requested for this display: the baked off-hand handler has nothing to work on
        }

        ApplyDirectMaterials(rctx, spec.materials, "HandItem");
        if (spec.geoCount > 0)
        {
            eng::SetGeosetVisible(rctx, 0, 0xFFFF, false);
            for (uint32_t i = 0; i < spec.geoCount; ++i)
                eng::SetGeosetVisible(rctx, spec.geoIds[i], spec.geoIds[i], true);
            EquipLog("  HandItem Direct: geosets shown=%u [%u %u %u %u], every other section of the instance hidden", spec.geoCount,
                     spec.geoIds[0], spec.geoCount > 1 ? spec.geoIds[1] : 0, spec.geoCount > 2 ? spec.geoIds[2] : 0,
                     spec.geoCount > 3 ? spec.geoIds[3] : 0);
        }

        // A mirrored off hand is flipped at render time (palette mirror), exactly as for a baked model that was not mirrored geometrically.
        if (a.invSlot == kInvSlotOffHand && spec.mirror && !a.sheathed && a.attachLink == kAttachHandLeft)
            g_offhandMirrorBySubObj[a.model].rctx[0] = rctx;

        EquipLog("  ApplyDirectWeapon: displayId=%u slot=%u link=%d instance=%p '%s' (mirror=%u)", a.displayId, a.invSlot, a.attachLink,
                 rctx, spec.modelPath, spec.mirror);
        return true;
    }

    void EquipExtension::OnHandItemAttached(const ev::HandItemAttachedArgs& a)
    {
        constexpr uint32_t kInvSlotOffHand = 16;
        constexpr int32_t  kAttachHandLeft = 2; // GEOCOMPONENTLINKS: 0 shield, 1 right hand, 2 left hand

        if (a.model && !a.removed && a.attachLink >= 0 && a.displayId != 0 && ApplyDirectWeapon(a)) return;

        if (a.invSlot != kInvSlotOffHand || !a.model) return;

        if (a.removed || a.sheathed || a.attachLink != kAttachHandLeft || a.displayId == 0)
        {
            // Removed, sheathed, or a shield: forget any runtime-mirror flag for this character so a recycled
            // instance address can never be mirrored by mistake.
            const auto it = g_offhandMirrorBySubObj.find(a.model);
            if (it != g_offhandMirrorBySubObj.end())
            {
                it->second.rctx[0] = nullptr;
                it->second.rctx[1] = nullptr;
            }
            return;
        }

        EquipLog("[HANDITEM] offhand attached: model=0x%p displayId=%u link=%d, applying offhand override",
                 a.model, a.displayId, a.attachLink);
        HandleOffhandWeaponOverride(nullptr, a.model, a.displayId);
    }

    // ─── Hand-item (weapon) model override ───────────────────────────────────────
    //
    // The client resolves a held weapon's model file from the ItemDisplayInfo record's Model1 name and loads
    // it straight from the archives. A weapon the sidecar changes (texture rows, geoset filter, or a distinct
    // offhand/mirrored model) only works if the client asks for the baked VIRTUAL model instead of the plain
    // one, so CCharacterComponent::AddHandItem asks this resolver for a replacement file name first.
    //
    // This replaces the injected build's two detours (ItemDisplayInfoLookup + CharAddHandItem), which had to
    // stash the display id by call-site return address because the already-resolved record carries none the
    // detour could see. In source the display id is simply the record's own id.
    namespace
    {
        // WoW equipment slot numbers as AddHandItem receives them.
        constexpr uint32_t kEquipSlotMainHand = 15;
        constexpr uint32_t kEquipSlotOffHand  = 16;
        constexpr uint32_t kEquipSlotRanged   = 17;

        bool ResolveHandItemModelFile(uint32_t displayId, uint32_t invSlot, char* out, size_t outSz)
        {
            if (invSlot != kEquipSlotMainHand && invSlot != kEquipSlotOffHand && invSlot != kEquipSlotRanged)
                return false;

            const bool isOffhand = (invSlot == kEquipSlotOffHand);
            char vkey[280] = {};

            // [Weapons] RenderMode=Direct: the client loads the REAL model; OnHandItemAttached then puts the sidecar's textures and
            // geoset filter on the attached instance (ApplyDirectWeapon). Nothing is baked for this display.
            {
                WxlWeaponDirectSpec direct;
                if (wxl::scripts::weaponextension::WeaponGetDirectSpec(displayId, invSlot, &direct))
                {
                    const char* name = direct.modelPath;
                    for (const char* p = direct.modelPath; *p; ++p)
                        if (*p == '\\' || *p == '/')
                            name = p + 1;
                    std::strncpy(out, name, outSz - 1);
                    out[outSz - 1] = '\0';
                    EquipLog("[HANDITEM] displayId=%u slot=%u: Direct, Model1 <- real '%s' (sidecar path '%s')", displayId, invSlot,
                             out, direct.modelPath);
                    return true;
                }
            }

            // Column 0 == Model1/Model1Path: the only column AddHandItem reads from the record.
            // Offhand: prefer an explicit offhand model (Model1OffhandPath). A displayId with no offhand row is
            // not necessarily "nothing to bake": natively offhand-only items (shields above all) have no separate
            // offhand model, their own Model1Path bake IS the correct model, so on an offhand miss fall back to the
            // ordinary mainhand bake. Mainhand and ranged always use the mainhand bake.
            bool overridden;
            if (isOffhand)
            {
                overridden = wxl::scripts::weaponextension::WeaponGetOffhandVirtualPath(displayId, 0, vkey, sizeof(vkey));
                if (!overridden)
                    overridden = wxl::scripts::weaponextension::WeaponGetVirtualPath(displayId, 0, vkey, sizeof(vkey));
            }
            else
            {
                overridden = wxl::scripts::weaponextension::WeaponGetVirtualPath(displayId, 0, vkey, sizeof(vkey));
            }

            if (!overridden)
            {
                if (wxl::LogThrottle("equip.handitem.none", 40, 200))
                    EquipLog("[HANDITEM] displayId=%u slot=%u (%s): no sidecar model, the client loads the record's own model",
                             displayId, invSlot, isOffhand ? "offhand" : (invSlot == kEquipSlotRanged ? "ranged" : "mainhand"));
                return false;
            }

            // The record's Model1 is a bare file name; the client prepends "Item\ObjectComponents\Weapon\"
            // (or ...\Shield\) itself. The baked virtual key is the full directory-qualified path, so hand back
            // only its file name or the client would double the prefix and miss the virtual file.
            const char* filename = vkey;
            for (const char* p = vkey; *p; ++p)
                if (*p == '\\' || *p == '/')
                    filename = p + 1;

            std::strncpy(out, filename, outSz - 1);
            out[outSz - 1] = '\0';
            EquipLog("[HANDITEM] displayId=%u slot=%u (%s): Model1 <- '%s' (virtual key '%s')",
                     displayId, invSlot, isOffhand ? "offhand" : (invSlot == kEquipSlotRanged ? "ranged" : "mainhand"),
                     out, vkey);
            return true;
        }
    }

    namespace
    {
        // The module API's hooks are C functions returning int.
        // [Weapons] CsvOnly in WXLSetup.ini (default 0): a weapon display that has a WXLWeaponModels.csv row is owned by the sidecar alone. The
        // resolver answers 2 for it, so the client leaves the ItemDisplayInfo record's own ModelTexture out of the attach (the CSV's texture rows
        // decide), and the DBC-authored virtual model names are not baked on demand (WeaponLazyResolve). Displays with no row stay as stock.
        bool WeaponsCsvOnly() noexcept
        {
            static const bool s_value = WxlIniGetBool("Weapons", "CsvOnly", false);
            return s_value;
        }

        int HandItemResolverC(uint32_t displayId, uint32_t invSlot, char* out, size_t outSize)
        {
            if (!ResolveHandItemModelFile(displayId, invSlot, out, outSize)) return 0;
            return WeaponsCsvOnly() ? 2 : 1;
        }

        int MirroredModelQueryC(const void* model)
        {
            return IsOffhandRuntimeMirrored(model) ? 1 : 0;
        }
    }

    void Create()
    {
        // Constructed explicitly from WxlModuleInit (Module.cpp), after the module API is bound.
        static EquipExtension s_equipExtension;
        (void)s_equipExtension;
        eng::SetHandItemModelResolver(&HandItemResolverC);
        eng::SetMirroredModelQuery(&MirroredModelQueryC);
    }
}
