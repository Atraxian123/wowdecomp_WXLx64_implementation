#include "Engine/Source/WXLApi/GhostHost.h"

#ifdef WXL_ALLOW_32BIT_HEADER   // the module API is 64-bit only: a 32-bit client keeps no-ops
namespace wxl::api::ghosthost
{
    void     SetEffects(const WxlGhostEffect*, uint32_t) {}
    int      Apply(uint64_t, uint32_t, uint32_t, uint32_t) { return 0; }
    void     Release(uint64_t, uint32_t) {}
    uint32_t States(WxlGhostState*, uint32_t) { return 0; }
    uint32_t AuraHolders(const uint32_t*, uint32_t, WxlGhostAuraHolder*, uint32_t) { return 0; }
    uint32_t ParticleColor(uint32_t, uint32_t, uint32_t) { return 0; }
    void     SetRendererActive(int) {}
    int      ShadersEnabled() { return 0; }
    int      ModelBoundsZ(void*, float*, float*) { return 0; }
    uint32_t BatchEnvUnits() { return 0; }
    void     Reset() {}
}
#else

#include "Engine/Source/Base/Status.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/CGxTexFlags.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Services/Texture.h"
#include "Engine/Source/Tempest/CiRect.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/ShaderEffect/ShaderEffect.h"
#include "Engine/Source/WXL/DrawContext.h"
#include "Engine/Source/WXL/Log.h"
#include "Engine/Source/WXLApi/GhostColor.h"
#include "Engine/Source/WXLApi/GhostTable.h"
#include "Engine/Source/WXLApi/ModelAccess.h"
#include "WoW/Source/DB/DBClient/DBClient.h"
#include "WoW/Source/DB/Rec/ParticleColorRec.h"
#include "WoW/Source/Object/ObjectClient/Object_C.h"
#include "WoW/Source/Object/ObjectClient/Unit_C.h"
#include "WoW/Source/ObjectMgrClient/ObjectMgrClient.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace wxl::api::ghosthost
{
    namespace
    {
        GhostTable g_table;

        CGUnit_C* Unit(uint64_t guid)
        {
            return static_cast<CGUnit_C*>(ClntObjMgrObjectPtr(WOWGUID{ guid }, TYPEMASK_UNIT, __FILE__, __LINE__));
        }

        // The root of a unit's model tree: its mount when it is mounted, else its own model. Everything the unit shows (mount, rider, gear)
        // ends at the same root when followed through the parents, which is how the renderer tells a batch is the unit's.
        const void* RootModel(CGUnit_C* unit)
        {
            CM2Model* model = unit ? unit->GetObjectModel() : nullptr;
            for (int hop = 0; model && model->m_attachParent && hop < 8; ++hop) model = model->m_attachParent;
            return model;
        }

        // The unit's mount, or null when it is not mounted: the model its own (the rider's, m_worldModel) is attached to. The rider hangs on the mount at the
        // mount's seat attachment, so the model at the other end of that attachment is the mount. (GetObjectModel() cannot be asked: while mounted it IS the
        // mount, which has no parent of its own.)
        CM2Model* MountOf(CGUnit_C* unit)
        {
            CM2Model* rider = unit ? unit->m_worldModel : nullptr;
            return rider ? rider->m_attachParent : nullptr;
        }

        // The overlay textures of the effects (WxlGhostEffect::overlayTexture): each file is opened once, with the flags the model textures get (trilinear, wrapping),
        // and kept for the rest of the process. What the renderer module is handed is the client's own D3D texture, which is made when the texture is first needed.
        struct OverlayTex { CTexture* tex = nullptr; CGxTex* gx = nullptr; bool failed = false; };
        std::unordered_map<std::string, OverlayTex> g_overlays;

        void* OverlayD3d(const char* path)
        {
            if (!path || !*path) return nullptr;
            OverlayTex& o = g_overlays[path];
            if (o.failed) return nullptr;
            if (!o.tex)
            {
                CGxTexFlags flags;
                flags.m_filter = GxTex_LinearMipLinear;
                flags.m_wrapU = 1;
                flags.m_wrapV = 1;
                o.tex = TextureCreate(path, flags, &GetGlobalStatusObj(), 0);
                if (!o.tex)
                {
                    o.failed = true;
                    wxl::LogCat("GHOST", "overlay texture '%s' could not be opened: the effect has no overlay", path);
                    return nullptr;
                }
            }
            if (!o.gx) o.gx = TextureGetGxTex(o.tex, 1, nullptr);      // waits for the file the first time
            if (!o.gx)
            {
                o.failed = true;
                wxl::LogCat("GHOST", "overlay texture '%s' has no image: the effect has no overlay", path);
                return nullptr;
            }
            if (!g_theGxDevicePtr->TexIsReadyNow(o.gx)) g_theGxDevicePtr->TexMarkForUpdate(o.gx, CiRect(0, 0, 0, 0), 1);     // created and filled now
            return g_theGxDevicePtr->TexIsReadyNow(o.gx) ? o.gx->m_apiSpecificData : nullptr;
        }

        // How far a texture that moves `perSecond` texture lengths per second has gone after `ageMs`, as the fraction of a length (0..1).
        float ScrollOffset(float perSecond, uint32_t ageMs)
        {
            if (perSecond == 0.0f) return 0.0f;
            const double v = std::fmod(static_cast<double>(perSecond) * static_cast<double>(ageMs) / 1000.0, 1.0);
            return static_cast<float>(v < 0.0 ? v + 1.0 : v);
        }

        struct AuraScan
        {
            const uint32_t*     spells;
            uint32_t            spellCount;
            WxlGhostAuraHolder* out;
            uint32_t            max;
            uint32_t            count;
        };

        int32_t AuraCallback(WOWGUID guid, void* param)
        {
            auto* s = static_cast<AuraScan*>(param);
            if (s->count >= s->max) return 1;

            CGObject_C* obj = ClntObjMgrObjectPtr(guid, static_cast<TypeMask>(TYPEMASK_OBJECT), __FILE__, __LINE__);
            if (!obj || !obj->m_obj || !(static_cast<uint32_t>(obj->m_obj->m_type) & TYPEMASK_UNIT)) return 1;

            CGUnit_C* unit = static_cast<CGUnit_C*>(obj);
            if (!unit->m_unit) return 1;

            const uint32_t auraCount = unit->GetAuraCount();
            for (uint32_t i = 0; i < auraCount && s->count < s->max; ++i)
            {
                AuraData* aura = unit->GetAura(i);
                if (!aura || aura->m_spellId <= 0) continue;
                const uint32_t spell = static_cast<uint32_t>(aura->m_spellId);
                if (s->spellCount && std::find(s->spells, s->spells + s->spellCount, spell) == s->spells + s->spellCount) continue;
                s->out[s->count++] = { guid.m_guid, aura->m_creator.m_guid, spell, 0 };
            }
            return 1;
        }
    }

    void SetEffects(const WxlGhostEffect* effects, uint32_t count) { g_table.SetEffects(effects, count); }

    int Apply(uint64_t unitGuid, uint32_t token, uint32_t effectId, uint32_t durationMs)
    {
        return g_table.Apply(unitGuid, token, effectId, durationMs, OsGetAsyncTimeMs()) ? 1 : 0;
    }

    void Release(uint64_t unitGuid, uint32_t token) { g_table.Release(unitGuid, token, OsGetAsyncTimeMs()); }

    uint32_t States(WxlGhostState* out, uint32_t max)
    {
        if (!out || !max) return 0;
        GhostTable::Shown shown[128];
        const uint32_t n = g_table.Resolve(OsGetAsyncTimeMs(), shown, std::min<uint32_t>(max, 128));

        uint32_t count = 0;
        for (uint32_t i = 0; i < n; ++i)
        {
            CGUnit_C* unit = Unit(shown[i].unit);
            const void* root = RootModel(unit);
            if (!root) continue;                                   // not visible (or no model yet): nothing to draw this frame
            // a unit with a mount-only effect has two sets of layers (see GhostTable::Shown): for the mount and for the rider and gear while it is mounted; with no
            // mount there is nothing for a mount-only effect to be on, and the unit shows what its ordinary effects give it
            // For the split sets the layer names the MOUNT itself as its model (not the root of the tree): the module then picks the mount's batches by that
            // exact model, and the rider's and the gear's as the models that hang on it.
            uint32_t scope = shown[i].scope;
            const void* model = root;
            if (scope != WXL_GHOST_SCOPE_ALL)
            {
                const CM2Model* mount = MountOf(unit);
                if (wxl::LogThrottle("ghost.mountscope", 6, 3000))
                    wxl::LogCat("GHOST", "mount-only: unit %llx effect %u scope %u mount %p root %p", static_cast<unsigned long long>(shown[i].unit), shown[i].fx->id, scope, static_cast<const void*>(mount), root);
                if (!mount)
                {
                    if (scope == WXL_GHOST_SCOPE_MOUNT) continue;
                    scope = WXL_GHOST_SCOPE_ALL;
                }
                else model = mount;
            }
            const WxlGhostEffect& fx = *shown[i].fx;
            // a color that shifts over time is worked out here, for this frame, from how long the effect has been on the unit
            const uint32_t tint = fx.colorShiftMs ? ShiftedColor(fx.colorCycleArgb, fx.colorShiftMs, shown[i].ageMs) : fx.colorArgb;
            const uint32_t sheen = fx.fresnelColorShiftMs ? ShiftedColor(fx.fresnelColorCycleArgb, fx.fresnelColorShiftMs, shown[i].ageMs) : fx.fresnelColorArgb;
            // the overlay: the texture (null while it is not loaded, or when the effect has none), how bright, and how far it has moved
            void* overlay = fx.overlayTexture[0] ? OverlayD3d(fx.overlayTexture) : nullptr;
            const float overlayIntensity = overlay ? (fx.overlayIntensity > 0.0f ? fx.overlayIntensity : 1.0f) * shown[i].fade : 0.0f;
            out[count++] = { model, fx.alpha * shown[i].fade, fx.ramp, tint, fx.type, fx.fresnelPower, fx.fresnelIntensity * shown[i].fade, fx.keepModel, shown[i].fade, sheen, scope,
                             overlay, overlayIntensity, ScrollOffset(fx.overlayScrollX, shown[i].ageMs), ScrollOffset(fx.overlayScrollY, shown[i].ageMs), fx.keepColors, fx.textureMode };
        }
        return count;
    }

    uint32_t AuraHolders(const uint32_t* spells, uint32_t spellCount, WxlGhostAuraHolder* out, uint32_t max)
    {
        if (!out || !max || (spellCount && !spells)) return 0;
        AuraScan scan{ spells, spellCount, out, max, 0 };
        ClntObjMgrEnumVisibleObjects(AuraCallback, &scan);
        return scan.count;
    }

    uint32_t ParticleColor(uint32_t id, uint32_t slot, uint32_t level)
    {
        if (slot > 2 || level > 2) return 0;
        ParticleColorRec* rec = g_particleColorDB.GetRecord(static_cast<int32_t>(id));
        if (!rec) return 0;
        const int32_t* const levels[3] = { rec->m_start, rec->m_mid, rec->m_end };
        return static_cast<uint32_t>(levels[level][slot]);          // a CImVector: 0xAARRGGBB
    }

    void SetRendererActive(int active) { wxl::events::SetGhostRendererActive(active != 0); }

    int ShadersEnabled() { return CShaderEffect::s_enableShaders ? 1 : 0; }

    int ModelBoundsZ(void* instance, float* minZ, float* maxZ) { return wxl::api::model::BoundsZ(instance, minZ, maxZ) ? 1 : 0; }

    uint32_t BatchEnvUnits() { return wxl::events::CurrentM2EnvUnits(); }

    void Reset()
    {
        g_table.Clear();
        wxl::events::SetGhostRendererActive(false);
    }
}
#endif
