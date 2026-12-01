// Ground decals (projected textures): which WMO faces they may land on. Opt-out.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// Every projected texture of the client, the targeting circle under the cursor, the selection rings, the spell area
// indicator and the ground textures of spell animations, collects the triangles it is drawn on with one world query
// (World::GetTris). For WMOs that query takes a face only if it is not flagged as collision geometry (flag 0x08 of
// the face), so that a decal does not land on the invisible walls and ramps WMOs have for the physics. A WMO whose
// floor faces are flagged both "render" (0x20) and "collision" (0x08), which is how custom and converted WMOs are
// usually built, is therefore skipped completely, and the decal falls through to the terrain under it.
//
//     [Decals]
//     WmoCollisionFaces=1     ; 1 (default): faces that are both render and collision count too; 0: as the stock client
//
// With 1, the one thing that can show is a decal on an invisible collision-only surface, wherever a WMO has one right
// under the decal's box.
//
// A model batch flagged "projected texture" (the 0x04 flag of its texture unit) draws its texture onto the ground under it: the
// client collects the triangles overlapping the projection's bounding box and draws each of them whole with the texture
// projected onto them. The triangles reach past the texture's rectangle, and a clamped texture repeats its edge texels there:
// the border of the texture is smeared outward in every direction. A transparent border keeps the decal to its rectangle.
//
//     [Decals]
//     ProjectedTextureBorder=1  ; 1 (default): outside its rectangle a projected texture is transparent; 0: it is clamped, as the stock client
//
// Only blend modes that a transparent texel leaves the ground alone for (alpha, additive and their variants) get the border;
// a modulating blend (Mod, Mod2x) would turn the ground black there and stays clamped.
#pragma once

namespace wxl::decals
{
    /// WXLSetup.ini [Decals] WmoCollisionFaces (default 1). Read once, logged once.
    bool WmoCollisionFaces();

    /// WXLSetup.ini [Decals] ProjectedTextureBorder (default 1). Read once, logged once.
    bool ProjectedTextureBorder();

    /// True while a projected model batch is drawing with a border: the device then binds texture 0 with a border address mode (when the
    /// texture is clamped and the GPU has one). Set by CM2SceneRender::DrawBatchProj around its draw.
    bool ProjectedBorderActive();
    void SetProjectedBorderActive(bool active);

    /// The extra bit this adds to the triangle query flags of a decal (not used by anything else of the world query).
    constexpr unsigned kQueryWmoCollisionFaces = 0x400000;
}
