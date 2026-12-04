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
    void     Reset() {}
}
#else

#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/ShaderEffect/ShaderEffect.h"
#include "Engine/Source/WXL/DrawContext.h"
#include "Engine/Source/WXLApi/GhostColor.h"
#include "Engine/Source/WXLApi/GhostTable.h"
#include "Engine/Source/WXLApi/ModelAccess.h"
#include "WoW/Source/DB/DBClient/DBClient.h"
#include "WoW/Source/DB/Rec/ParticleColorRec.h"
#include "WoW/Source/Object/ObjectClient/Object_C.h"
#include "WoW/Source/Object/ObjectClient/Unit_C.h"
#include "WoW/Source/ObjectMgrClient/ObjectMgrClient.h"

#include <algorithm>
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
            const void* root = RootModel(Unit(shown[i].unit));
            if (!root) continue;                                   // not visible (or no model yet): nothing to draw this frame
            const WxlGhostEffect& fx = *shown[i].fx;
            // a color that shifts over time is worked out here, for this frame, from how long the effect has been on the unit
            const uint32_t tint = fx.colorShiftMs ? ShiftedColor(fx.colorCycleArgb, fx.colorShiftMs, shown[i].ageMs) : fx.colorArgb;
            const uint32_t sheen = fx.fresnelColorShiftMs ? ShiftedColor(fx.fresnelColorCycleArgb, fx.fresnelColorShiftMs, shown[i].ageMs) : fx.fresnelColorArgb;
            out[count++] = { root, fx.alpha * shown[i].fade, fx.ramp, tint, fx.type, fx.fresnelPower, fx.fresnelIntensity * shown[i].fade, fx.keepModel, shown[i].fade, sheen };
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

    void Reset()
    {
        g_table.Clear();
        wxl::events::SetGhostRendererActive(false);
    }
}
#endif
