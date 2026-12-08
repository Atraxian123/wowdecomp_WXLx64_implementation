// WXL: retail-style interior lighting of WMOs, from the "<root name>.wlx" sidecar that wxl-converter writes beside a root WMO.
// Format: docs/WMO_LIGHTING_SIDECAR.md (WlxHeader / WlxGroupSummary / WlxEntry, little endian). Nothing is copied from it
// into the converted WMO; this module only reads the sidecar.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// The 3.3.5a client lights an INTERIOR group (MOGP flag 0x2000) from its baked vertex colours (MOCV) alone, modulated 2x, and
// ignores the light list. Interiors converted from a modern client carry almost black MOCV (the lighting lives in chunks the
// 3.3.5a format has no slot for), or the converter's flat "brightness floor" instead. With a sidecar this module rebuilds the
// vertex colours of every interior group once, on the CPU, the way the retail data describes them:
//
//     colour(v) = ambient(normal(v)) * AmbientScale  +  MocvScale * 2 * sourceMOCV(v)  +  LightScale * sum over lights
//
//   ambient    the group's MDAL colour (a flat replacement) when it has one, else the root's MAVG volume, three colours
//              blended by the vertex normal (colour1 straight up, colour2 sideways, colour3 straight down), else MOHD's ambient.
//   sourceMOCV the un-fixed MOCV copied into the sidecar (the converted file's own MOCV has been boosted by the converter).
//   lights     the root's MNLD list (modern light definitions, 184 bytes each: colour, position, attenuation start/end,
//              intensity): linear falloff between attenStart and attenEnd, Lambert on the vertex normal (with a small wrap).
//
// The colours are stored the way the client reads them (displayed = stored * 2, alpha untouched, so the transition batches keep
// their blend weights), written into CMapObjGroup::m_colorVertexList in place before the group is first drawn and before the
// client's own portal fade (AttenTransVerts) runs on them. Exterior groups (0x8) keep the stock world lighting.
//
// The WMO's own doodads (the M2 models listed in MODD) are not lit from those vertex colours: the stock client lights one
// from its MODD colour (CMap::CreateDoodadDef), which after the conversion no longer matches the room. For a doodad in a
// group this module bakes, the colour comes from the same model at the doodad's position instead (ambient + the MNLD lights
// reaching it, no facing term: the model has its own normals), through the client's own AdjustLightmap, so a doodad under a
// blue lamp is lit blue and one by a torch orange, with the client's brightness limits for doodads unchanged.
//
// Without a sidecar, or for a group the sidecar has nothing for (no ambient volume, no lights), nothing changes.
//
//     [WMO Retail Interior]
//     WMORetailInterior=1      ; 1 = look for <root>.wlx beside every root WMO that is loaded (default 0). The spelling
//                              ; WMORetaiInterior is accepted too. Read when a root WMO loads: reload the area to apply.
//     AmbientScale=1.0         ; multiplies the ambient term
//     LightScale=1.0           ; multiplies the sum of the MNLD lights (0 = no local lights)
//     MocvScale=1.0            ; weight of the source vertex colours (0 = ignore them)
//     MaxBright=1.5            ; per channel cap on the lit result (1.0 = the texture's own colour, 2.0 = the client's limit)
//     Wrap=0.25                ; Lambert wrap: 0 = hard terminator, 1 = flat (light reaches faces turned away from it)
//     SpotAsPoint=1            ; MNLD spot lights (type 1) are lit as point lights (their cone is not decoded); 0 skips them
//     DoodadSets=0             ; MNLD lights belong to a doodad set; only these sets' lights are baked (comma separated).
//                              ; The colours are shared by every placement of the WMO, so one set list serves all of them.
//     Doodads=1                ; 1 = the WMO's doodads in baked groups take their colour from the same lights (0 = stock MODD colour)
//     Log=0                    ; 1 = one line per sidecar and per baked group (category RETAILINT)
#pragma once

#include <cstdint>

class C3Vector;
class CMapDoodadDef;
class CMapObj;
class CMapObjGroup;

namespace wxl::retailint
{
    /// True when [WMO Retail Interior] WMORetailInterior=1.
    bool Enabled();

    /// Looks for "<root>.wlx" beside the root WMO and queues its read on the async file queue (same priority as the root WMO's
    /// own read). Does nothing when the module is off or the file does not exist. Call once the root's name is final.
    void Load(CMapObj* mapObj, const char* wmoName);

    /// Frees what Load made for this root and cancels a read still in flight. Safe when nothing was loaded.
    void Unload(CMapObj* mapObj);

    /// Rebuilds the vertex colours of one interior group from the root's sidecar, once per load of the group. Call at the start
    /// of CMapObj::RenderGroup, before the client's portal fade. Costs one empty() test while no root has a sidecar. A group
    /// reached before its sidecar has arrived is baked as soon as it is there (its vertex buffers are refilled).
    void PrepareGroup(CMapObj* mapObj, CMapObjGroup* group, int32_t groupIndex);

    /// Sets the ambient and diffuse colour of one of the WMO's doodads from the sidecar's lights, when the doodad sits in an
    /// interior group the sidecar describes. `localPos` is the doodad's position in WMO space (SMODoodadDef::m_position).
    /// Call right after CMap::CreateDoodadDef has marked the doodad interior. Doodads made before the sidecar arrived are
    /// done when it does. Does nothing without a usable sidecar or with Doodads=0.
    void LightDoodad(CMapObj* mapObj, uint32_t groupNum, const C3Vector& localPos, CMapDoodadDef* doodad);
}
