// See WmoDoodadHover.h.
#include "WoW/Source/Ui/WmoDoodadHover.h"

#include <cstdint>
#include <cstdio>

#include "Engine/Source/Base/Coordinate.h"
#include "Engine/Source/Frame/CSimpleTop.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Model2/M2Scene.h"
#include "Engine/Source/Model2/M2Shared.h"
#include "Engine/Source/Os/TimeManager.h"
#include "Engine/Source/Tempest/C44Matrix.h"
#include "Engine/Source/WXL/Ini.h"
#include "WoW/Source/Ui/ChatFrame.h"
#include "WoW/Source/Ui/WorldFrame.h"
#include "WoW/Source/UIUtil/Camera.h"
#include "WoW/Source/WorldClient/Map.h"
#include "WoW/Source/WorldClient/MapBaseObj.h"
#include "WoW/Source/WorldClient/MapDoodadDef.h"
#include "WoW/Source/WorldClient/MapObj.h"
#include "WoW/Source/WorldClient/MapObjDef.h"
#include "WoW/Source/WorldClient/World.h"

namespace wxl::doodadhover
{
    namespace
    {
        const char* const kSection = "WMO Doodad Hover";

        // The flags the client's own cursor pick uses for objects (CGWorldFrame::HitTest, 0x1000124): WMO faces and the models
        // standing in the WMO groups, the models measured by their visible triangles, culled models left out.
        constexpr uint32_t kPickFlags = 0x1000124;
        constexpr uint32_t kDefIgnoreFlags = 0x100;           // placements flagged "no hit test", as CMap::Intersect does
        constexpr uint16_t kMapBaseObjDoodad = 0x40;           // CMapBaseObj::m_type
        constexpr uint16_t kMapBaseObjDefGroup = 0x10;
        constexpr uint16_t kMapBaseObjDef = 0x8;
        constexpr uint16_t kMapBaseObjEntity = 0x20;           // game objects and the like (CMapEntity)

        uint32_t s_lastTick = 0;
        const void* s_lastDoodad = nullptr;                    // what was named last (its owner, or the model); null when the cursor is on nothing to name

        // The WMO a doodad stands in: its parent link is the placement's group (type 0x10), whose own parent is the placement.
        bool WmoOf(CMapDoodadDef* doodad, CMapObjDefGroup** group, CMapObjDef** placement)
        {
            for (CMapBaseObjLink* link = doodad->m_parentLinkList.Head(); link; link = doodad->m_parentLinkList.Next(link)) {
                CMapBaseObj* parent = link->m_ref;

                if (!parent || !(parent->m_type & kMapBaseObjDefGroup)) {
                    continue;
                }

                *group = static_cast<CMapObjDefGroup*>(parent);
                CMapBaseObjLink* up = parent->m_parentLinkList.Head();
                CMapBaseObj* def = up ? up->m_ref : nullptr;
                *placement = (def && (def->m_type & kMapBaseObjDef)) ? static_cast<CMapObjDef*>(def) : nullptr;
                return true;
            }

            return false;
        }

        // Every model the world scene drew this frame, not only those the map's own pick visits (units, the player, attached
        // items, spell and client-side models too). Returns one that is nearer than `distance` (a fraction of the line), or
        // null. It is the scene's own triangle test, with each model linked into its hit test list by hand.
        CM2Model* NearestSceneModel(const C3Vector& start, const C3Vector& end, float distance)
        {
            CM2Scene* scene = World::s_m2Scene;
            scene->BeginHitTest();

            for (CM2Model* model = scene->m_modelList; model; model = model->m_sceneNext) {
                if (!(model->m_fFlags & 1) || model->m_frameStamp != scene->m_frameStamp) {
                    continue; // not loaded, or not drawn
                }

                if (!model->m_hitTestPrev) {
                    model->m_hitTestPrev = &scene->m_hitTestList;
                    model->m_hitTestNext = scene->m_hitTestList;
                    scene->m_hitTestList = model;

                    if (model->m_hitTestNext) {
                        model->m_hitTestNext->m_hitTestPrev = &model->m_hitTestNext;
                    }
                }

                model->m_hitTestMode = 0; // every visible triangle
                model->m_hitTestOwner = reinterpret_cast<void*>(static_cast<intptr_t>(-1)); // none: the model itself is wanted
                model->m_hitTestGroup = 0;
            }

            const C3Vector localStart = start * CWorldScene::camTransportView;
            const C3Vector localEnd = end * CWorldScene::camTransportView;
            float t = distance;
            scene->m_lastHit.m_model = nullptr;
            scene->EndHitTest(localStart, localEnd, t, 0);

            CM2Model* model = t < distance ? scene->m_lastHit.m_model : nullptr;
            scene->m_lastHit.m_model = nullptr;
            scene->m_lastHitOwner = nullptr;
            return model;
        }

        // The model under the cursor, or null; `*owner` is what the scene says owns it (a doodad placement, a game object).
        // The cursor line is built the way CGWorldFrame::HitTestPoint builds it. With `all` the terrain half of the pick runs too (the doodads
        // standing in the terrain chunks, the game objects), not only the WMO half.
        CM2Model* ModelUnderCursor(CGWorldFrame* frame, bool all, CMapBaseObj** owner)
        {
            *owner = nullptr;
            CSimpleTop* top = CSimpleTop::GetInstance();

            if (!top || top->m_mouseFocus != frame || !frame->m_camera || !World::s_m2Scene) {
                return nullptr; // the cursor is over the interface, not the world
            }

            C2Vector ddc = { 0.0f, 0.0f };
            NDCToDDC(top->m_mousePosition.m_x, top->m_mousePosition.m_y, &ddc.x, &ddc.y);

            CGxDevice* device = g_theGxDevicePtr;
            C44Matrix projection;
            C44Matrix view;
            projection = device->m_projection;
            CGxMatrixStack& stack = device->m_xforms[GxXform_View];
            view = stack.m_mtx[stack.m_level];
            frame->m_camera->SetupWorldProjection(frame->m_viewportDDC);

            C3Vector start = { 0.0f, 0.0f, 0.0f };
            C3Vector end = { 0.0f, 0.0f, 0.0f };
            const bool haveLine = frame->GetLineSegment(ddc.x, ddc.y, &start, &end) != 0;

            g_theGxDevicePtr->XformSetProjection(projection);
            g_theGxDevicePtr->XformSetView(view);

            if (!haveLine) {
                return nullptr;
            }

            // CMap::VectorIntersect is the WMO half of CMap::Intersect, and it leaves the model it found in the scene's last
            // hit. CMap::Intersect itself is not used: its terrain half clears that hit again. What the query touches besides
            // is put back: the model hit, and the collision object the movement code reads after its own queries.
            World::s_m2Scene->m_lastHit.m_model = nullptr;
            World::s_m2Scene->m_lastHitOwner = nullptr;
            const WOWGUID savedCollision = s_lastCollisionGUID;

            CMap::s_queryTag++;
            float distance = 1.0f;
            CM2Model* terrainModel = nullptr;
            CMapBaseObj* terrainOwner = nullptr;

            if (all) {
                // The terrain half first, on its own: it runs with the same distance as the WMO half below, which then only reports what is
                // closer. Its hit is taken out of the scene before the WMO half starts, because that half writes into the same place.
                CMap::VectorIntersectTerrain(&start, &end, &distance, kPickFlags, nullptr);
                terrainModel = World::s_m2Scene->m_lastHit.m_model;
                terrainOwner = static_cast<CMapBaseObj*>(World::s_m2Scene->m_lastHitOwner);
                World::s_m2Scene->m_lastHit.m_model = nullptr;
                World::s_m2Scene->m_lastHitOwner = nullptr;
            }

            uint16_t hitIndex = 0xFFFF;
            CMapObj* mapObj = nullptr;
            CMapObjDef* mapObjDef = nullptr;
            CMapObjDefGroup* mapObjDefGroup = nullptr;
            const bool wmoHit = CMap::VectorIntersect(&start, &end, kPickFlags, kDefIgnoreFlags, &distance, &hitIndex, &mapObj, &mapObjDef, &mapObjDefGroup);

            s_lastCollisionGUID = savedCollision;

            CM2Model* model = World::s_m2Scene->m_lastHit.m_model;
            CMapBaseObj* hitOwner = static_cast<CMapBaseObj*>(World::s_m2Scene->m_lastHitOwner);
            World::s_m2Scene->m_lastHit.m_model = nullptr;
            World::s_m2Scene->m_lastHitOwner = nullptr;

            if (all && !wmoHit) {
                // nothing in a WMO was closer than what the terrain half found: that is what is under the cursor
                model = terrainModel;
                hitOwner = terrainOwner;
            }

            if (all) {
                // anything the two halves above do not visit, if it is in front of what they found
                CM2Model* nearer = NearestSceneModel(start, end, distance);

                if (nearer && nearer != model) {
                    model = nearer;
                    hitOwner = nullptr;
                }
            }

            if (!model) {
                return nullptr;
            }

            if (!all && (!hitOwner || !(hitOwner->m_type & kMapBaseObjDoodad))) {
                return nullptr; // WMO doodads only
            }

            *owner = hitOwner;
            return model;
        }
    }

    bool Enabled()
    {
        return wxl::ini::GetBool(kSection, "WMODoodadHover", false);
    }

    void Update(CGWorldFrame* frame)
    {
        if (!Enabled()) {
            s_lastDoodad = nullptr;
            return;
        }

        const uint32_t now = OsGetAsyncTimeMs();
        const uint32_t interval = static_cast<uint32_t>(wxl::ini::GetInt(kSection, "IntervalMs", 100));

        if (now - s_lastTick < interval) {
            return;
        }

        s_lastTick = now;

        if (!CGChat::m_loaded) {
            return;
        }

        const bool all = wxl::ini::GetBool(kSection, "AllModels", false);
        CMapBaseObj* owner = nullptr;
        CM2Model* model = ModelUnderCursor(frame, all, &owner);
        CMapObjDefGroup* group = nullptr;
        CMapObjDef* placement = nullptr;
        const bool isDoodad = owner && (owner->m_type & kMapBaseObjDoodad);
        const bool inWmo = isDoodad && WmoOf(static_cast<CMapDoodadDef*>(owner), &group, &placement);

        if (!model || (!all && !inWmo)) {
            s_lastDoodad = nullptr; // on nothing to name: the next model is named even if it is the one left a moment ago
            return;
        }

        const void* key = owner ? static_cast<const void*>(owner) : static_cast<const void*>(model);

        if (key == s_lastDoodad) {
            return;
        }

        s_lastDoodad = key;

        const CM2Shared* shared = model->m_shared;
        const char* name = nullptr;

        if (shared) {
            name = (!wxl::ini::GetBool(kSection, "FullPath", true) && shared->m_fileNameWithoutPath) ? shared->m_fileNameWithoutPath : shared->m_fileName;
        }

        const char* kind = inWmo ? "WMO doodad" : isDoodad ? "doodad" : (owner && (owner->m_type & kMapBaseObjEntity)) ? "object" : model->m_attachParent ? "attached model" : "model";
        char text[768];

        if (inWmo && wxl::ini::GetBool(kSection, "ShowWmo", false) && placement && placement->m_owner) {
            std::snprintf(text, sizeof(text), "|cff7fd4ff[%s]|r %s  |cff9d9d9d(%s, group %u)|r", kind, name ? name : "(unnamed model)", placement->m_owner->m_wmoName,
                          static_cast<unsigned>(group->m_groupNum));
        } else {
            std::snprintf(text, sizeof(text), "|cff7fd4ff[%s]|r %s", kind, name ? name : "(unnamed model)");
        }

        CGChat::AddChatMessage(text, CHAT_MSG_SYSTEM, nullptr, 0, nullptr, nullptr, nullptr, WOWGUID(), 0, WOWGUID(), 0, false, nullptr);
    }
}
