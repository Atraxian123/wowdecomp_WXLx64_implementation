// Terrain sidecar (.adx): draws the texture layers the 3.3.5a ADT cannot carry.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// The retail -> 3.3.5a converter keeps at most 4 layers per terrain chunk in the MCLY / MCAL of the converted ADT, so a
// chunk that has 5 to 8 layers in the retail data (the sample has up to 8, and the format has no cap) loses the rest.
// With the converter's "Extract sidecar" option on it writes <tile>.adx next to <tile>.adt with every layer and its
// unreduced 8 bit alpha map. This module reads that file and draws the layers beyond the ones the ADT carries.
//
// How it draws
// ------------
// The stock terrain pass draws layer 0 opaque and layers 1..3 as alpha blended passes over it (the "multipass" shader
// path: terrain pixel shader 0, one blend texture whose R / G / B hold the alphas of layers 1 / 2 / 3 and whose A holds
// the shadow). A layer N > 3 is exactly one more such pass over the result, so after the engine has drawn a chunk this
// module draws the extra layers the same way, three per blend texture, with:
//   * the same vertex buffers, the same vertex shader (or fixed function lighting) and the same pixel shader,
//   * 8 bit alpha straight from the sidecar (built with the engine's own CMapRenderChunk::UnpackAlphaShadowBits, so
//     the shadow channel is the chunk's real shadow map),
//   * the layer's MCLY flags honoured the way the engine does (0x80 no lighting, 0x40 animated).
// The .adx is read through the engine's async file queue (like the ADT itself), never on the render path. Until it has
// arrived the tile is drawn as the stock client would, and the extra layers appear when the data is in. A request that is
// still queued or being read when the tile is purged is cancelled with AsyncFile::Cancel.
// Chunks that have extra layers are never merged with a neighbour into one render chunk (CanMergeChunkLayers).
//
// Not done (see README, "Terrain sidecar")
//   * layers 0..3 stay at the 4 bit precision of the converted ADT (the shaders take them from the 4444 blend texture),
//   * height textures / MTXP height blending and the MTXP UV scale are parsed (AdxFile.h) but not applied,
//   * the fixed function (no pixel shader) and the big alpha (MPHD flag 0x4) terrain paths are left alone.
//
// Settings, WXL\WXLSetup.ini:
//     [TerrainSidecar]
//     Enabled=0           ; 1 = look for <tile>.adx beside every loaded tile and draw its extra layers
//     MaxExtraLayers=12   ; 1..12, extra layers drawn per chunk (3 per pass)
//     DebugMissingTextures=0 ; 1 = log missing / unloadable textures and a per-tile summary
//     AdditiveBlend=1     ; 1 = blend the layers as the retail data means it (additive weights), not as a lerp chain of the raw alphas
//     SpecularNameFix=1   ; 1 = load a ground texture under the name the ADT gives when it already ends in _s.blp (or has no _s variant)
//     WMOScale=1          ; 1 = a WMO placed by the ADT (MODF) is scaled by the scale the entry holds (1024 = 1.0; 0 = 1.0), models and collision alike
//     DebugTintExtra=0    ; 1 = draw the extra layers as flat colours (4 red, 5 blue, 6 yellow, 7 magenta, 8+ cyan)
// Log lines (WXL.log, [Log] Enabled=1) are in category TERRAIN.
#pragma once

#include <cmath>
#include <cstdint>

class CMapArea;
class CMapChunk;
class CMapRenderChunk;

namespace TerrainSidecar
{
    /// The scale of a WMO placement, from SMMapObjDef::m_scale (a MODF entry, 1024 = 1.0; the 3.3.5 format has 0 there: 1.0). 1.0 when
    /// [TerrainSidecar] WMOScale is off. The factor goes into the placement's matrix (CMap::CreateMapObjDef), so the model, the collision
    /// facets (which are built through that matrix), the culling box and the doodads placed inside the WMO all follow it.
    float WmoScale(uint16_t raw);

    /// The uniform scale a placement matrix carries: the length of its first row (a0, a1, a2). 1.0 for a matrix with no scale.
    inline float MatrixScale(float a0, float a1, float a2)
    {
        return std::sqrt(a0 * a0 + a1 * a1 + a2 * a2);
    }

    /// CMapArea::Load: remembers which file the tile came from. No file access here.
    void OnAreaLoad(CMapArea* area, const char* adtFileName);

    /// CMapArea::Purge / destructor: frees everything held for the tile (textures included). Safe to call twice.
    void OnAreaPurge(CMapArea* area);

    /// RenderChunksSinglePass, between RenderSetup and the engine's own draw of the render chunk: when the chunk has 3 or more
    /// layers in the sidecar, gives the engine a blend texture holding the sidecar's alphas converted from additive weights to
    /// the lerp chain the 3.3.5 shaders implement (8 bit instead of 4, see Prepare in TerrainSidecar.cpp).
    void BeginChunk(CMapRenderChunk* renderChunk);

    /// Right after the engine's draw: puts the engine's own blend texture back. Always call it when BeginChunk was called.
    void EndChunk(CMapRenderChunk* renderChunk);

    /// CMapArea::LoadTerrainTexture, specular terrain branch: true when the texture must be loaded under the name the ADT
    /// gives instead of the "_s" variant the stock client derives from it. Retail data already lists the "_s.blp" file, so
    /// the stock rule would ask for "..._s_s.blp", which does not exist (the engine then draws its placeholder: the ground
    /// comes out as one flat colour). Also true when the "_s" variant is not on disk.
    bool UseTextureNameAsIs(const char* name);

    /// True when the sidecar gives this chunk layers the converted ADT does not have, or may still give it some (the
    /// tile's .adx is queued but not read yet). Starts the asynchronous read the first time it is asked about a tile.
    /// Used to keep such chunks out of merged render chunks.
    bool ChunkHasExtraLayers(CMapChunk* chunk);

    /// Called right after the engine has drawn the render chunk's own layers (state as left by RenderSetup and the
    /// single pass / multipass draw). Draws the extra layers; does nothing when there are none.
    void RenderExtraLayers(CMapRenderChunk* renderChunk);
}
