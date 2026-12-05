// Which M2 model the renderer is drawing right now, for the device layer's OnM2BatchDraw emit.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// The M2 renderer knows the model but not the D3D draw parameters; the device's Draw() knows the parameters but
// not the model. CM2SceneRender::DrawBatch holds a ScopedM2Model across its Draw() calls, and the device reads
// CurrentM2Model() right after its native DrawIndexedPrimitive, which is enough to emit M2BatchDrawArgs.
// Single-threaded on purpose: both sides run on the render thread.
#pragma once

#include <cstdint>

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

    /// Which texture units of an M2 batch are environment-mapped (read by the direction the surface faces, a sphere map, instead of by the model's own
    /// coordinates), as the client reads it off the batch's shader id: CM2Shared::GetEffect picks the "Env" vertex shaders by bit 0x80 (the first unit)
    /// and bit 0x08 (the second unit, when there is one), and the fixed combiners 0x8001..0x8003 (a base unit and an environment unit) by the id.
    /// Bit 0 = unit 0, bit 1 = unit 1. Bit 4 is set when unit 0's texture matrix is the one of stage 1 (CM2SceneRender::SetupTextures' envSecond:
    /// a single texture on a batch flagged 0x4000), so a module that moves the texture knows which constants are its.
    constexpr uint32_t kEnvUnit0 = 1u, kEnvUnit1 = 2u, kEnvMatrixStage1 = 16u;

    constexpr uint32_t M2EnvUnits(uint32_t shader, uint32_t textureCount)
    {
        uint32_t mask = 0;
        if (shader & 0x8000u)
        {
            const uint32_t id = shader & 0x7FFFu;
            if (id >= 1u && id <= 3u && textureCount >= 2u) mask |= kEnvUnit1;
            return mask;
        }
        if (shader & 0x80u) mask |= kEnvUnit0;
        if (textureCount >= 2u && (shader & 0x08u)) mask |= kEnvUnit1;
        if ((mask & kEnvUnit0) && textureCount == 1u && (shader & 0x4000u)) mask |= kEnvMatrixStage1;
        return mask;
    }

    inline uint32_t& CurrentM2EnvUnitsSlot()
    {
        static uint32_t s_units = 0;
        return s_units;
    }

    /// The environment-mapped units of the batch being drawn (M2EnvUnits), 0 outside a DrawBatch.
    inline uint32_t CurrentM2EnvUnits() { return CurrentM2EnvUnitsSlot(); }

    class ScopedM2EnvUnits
    {
    public:
        explicit ScopedM2EnvUnits(uint32_t units) : m_prev(CurrentM2EnvUnitsSlot()) { CurrentM2EnvUnitsSlot() = units; }
        ~ScopedM2EnvUnits() { CurrentM2EnvUnitsSlot() = m_prev; }
        ScopedM2EnvUnits(const ScopedM2EnvUnits&)            = delete;
        ScopedM2EnvUnits& operator=(const ScopedM2EnvUnits&) = delete;

    private:
        uint32_t m_prev;
    };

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
