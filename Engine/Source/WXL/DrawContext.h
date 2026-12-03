// Which M2 model the renderer is drawing right now, for the device layer's OnM2BatchDraw emit.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// The M2 renderer knows the model but not the D3D draw parameters; the device's Draw() knows the parameters but
// not the model. CM2SceneRender::DrawBatch holds a ScopedM2Model across its Draw() calls, and the device reads
// CurrentM2Model() right after its native DrawIndexedPrimitive, which is enough to emit M2BatchDrawArgs.
// Single-threaded on purpose: both sides run on the render thread.
#pragma once

namespace wxl::events
{
    inline void*& CurrentM2ModelSlot()
    {
        static void* s_model = nullptr;
        return s_model;
    }

    /// The model being drawn, or null outside a DrawBatch.
    inline void* CurrentM2Model() { return CurrentM2ModelSlot(); }

    /// True when WXLSetup.ini [Outline] TransparentUnits=1. DrawBatch then names the model in every pass instead of
    /// only the opaque one, so the unit outline also receives the batches of blended, see-through models (ghosts,
    /// spirits), which the renderer draws in the later passes. Read once; defined in DrawContext.cpp.
    bool BlendedM2BatchesWanted();

    /// The ghost renderer module (wxl_ghost) asks for every batch of the models it draws to be named in every pass, for as long as some
    /// unit has an effect (the module API's ghostSetRendererActive). Defined in DrawContext.cpp.
    void SetGhostRendererActive(bool active);

    class ScopedM2Model
    {
    public:
        explicit ScopedM2Model(void* model) : m_prev(CurrentM2ModelSlot()) { CurrentM2ModelSlot() = model; }
        ~ScopedM2Model() { CurrentM2ModelSlot() = m_prev; }
        ScopedM2Model(const ScopedM2Model&)            = delete;
        ScopedM2Model& operator=(const ScopedM2Model&) = delete;

    private:
        void* m_prev;
    };
}
