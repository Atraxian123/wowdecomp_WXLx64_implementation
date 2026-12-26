// The world's depth as a texture a shader can read.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
#pragma once

#include <d3d9.h>

namespace wxl::ssao
{
    // Acquire() answers with the depth currently bound, as an INTZ texture of the same size:
    //  - the bound surface already is one (the modern water substitutes such a depth without MSAA): used as it is;
    //  - otherwise it is copied into our own, resolving MSAA, with the driver's RESZ resolve (AMD, Intel, DXVK) or
    //    NVAPI (NVIDIA). The client's depth surface is never replaced.
    class DepthResolve
    {
    public:
        // Call with the device state saved: the RESZ copy changes bindings. Null when the depth cannot be read.
        // The texture is borrowed: valid until Release().
        IDirect3DTexture9* Acquire(IDirect3DDevice9* dev, IDirect3DSurface9* bound, const D3DSURFACE_DESC& desc);
        // Before a device reset, and when switched off.
        void Release();
        const char* Method() const;

    private:
        enum class Kind { Unknown, Resz, Nvapi, None };

        void Probe(IDirect3DDevice9* dev);
        bool Register(IDirect3DSurface9* source);
        void ReleaseCopy();   // the texture only: what the driver can do stays known

        Kind m_kind = Kind::Unknown;
        IDirect3DTexture9* m_copy = nullptr;
        IDirect3DTexture9* m_direct = nullptr;
        IDirect3DSurface9* m_registered = nullptr;   // NVAPI only
        UINT m_width = 0, m_height = 0;
        bool m_copyFailed = false;
    };
}
