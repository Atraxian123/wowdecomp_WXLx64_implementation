// The client's side of the post-processing slot: raises OnWorldRenderEnd for modules such as wxl_bloom.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

namespace wxl::api::postfxhost
{
    /// The 3D world is drawn; floating names, chat bubbles and the interface are not. x0..y1 are the values the world
    /// frame gave GxXformSetViewport (0..1, y upward); toTexture says the frame is being rendered into a texture.
    void WorldSceneDone(float x0, float x1, float y0, float y1, bool toTexture);

    /// The opaque world is drawn (colour and depth); liquids, particles and effects are not. Same arguments.
    void OpaqueWorldDone(float x0, float x1, float y0, float y1, bool toTexture);
}
