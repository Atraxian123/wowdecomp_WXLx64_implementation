// See DepthResolve.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "DepthResolve.h"

#include "wxl_module.hpp"

#include <cstring>
#include <cwchar>

namespace wxl::ssao
{
    namespace
    {
        constexpr D3DFORMAT kIntz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
        constexpr D3DFORMAT kResz = static_cast<D3DFORMAT>(MAKEFOURCC('R', 'E', 'S', 'Z'));
        constexpr DWORD kReszResolve = 0x7FA05000;   // the value of D3DRS_POINTSIZE that asks for the copy
        constexpr DWORD kNvidia = 0x10DE;

        // IID_IDirect3DTexture9, spelled out so that the module needs no dxguid.lib.
        constexpr GUID kTextureIid = { 0x85c31227, 0x3de5, 0x4f00, { 0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5 } };

        struct Nvapi
        {
            int (__cdecl* registerResource)(IDirect3DResource9*) = nullptr;
            int (__cdecl* unregisterResource)(IDirect3DResource9*) = nullptr;
            int (__cdecl* stretchRect)(IDirect3DDevice9*, IDirect3DResource9*, const RECT*, IDirect3DResource9*,
                                       const RECT*, D3DTEXTUREFILTERTYPE) = nullptr;
            bool ok = false;
        };

        const Nvapi& LoadNvapi()
        {
            static const Nvapi api = [] {
                Nvapi n;
                HMODULE lib = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                auto query = lib ? reinterpret_cast<void* (__cdecl*)(unsigned)>(
                                       reinterpret_cast<void*>(GetProcAddress(lib, "nvapi_QueryInterface")))
                                 : nullptr;
                if (!query) return n;
                auto initialize = reinterpret_cast<int (__cdecl*)()>(query(0x0150E828));
                if (!initialize || initialize() != 0) return n;
                n.registerResource = reinterpret_cast<decltype(n.registerResource)>(query(0xA064BDFC));
                n.unregisterResource = reinterpret_cast<decltype(n.unregisterResource)>(query(0xBB2B17AA));
                n.stretchRect = reinterpret_cast<decltype(n.stretchRect)>(query(0x22DE03AA));
                n.ok = n.registerResource && n.unregisterResource && n.stretchRect;
                return n;
            }();
            return api;
        }

        // NVAPI talks to the system's own Direct3D 9; handed a wrapper's objects it cannot work.
        bool SystemD3d9()
        {
            wchar_t module[MAX_PATH] = {}, system[MAX_PATH] = {};
            HMODULE d3d9 = GetModuleHandleW(L"d3d9.dll");
            if (!d3d9 || !GetModuleFileNameW(d3d9, module, MAX_PATH) || !GetSystemDirectoryW(system, MAX_PATH)) return false;
            return _wcsnicmp(module, system, std::wcslen(system)) == 0;
        }

        template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }
    }

    const char* DepthResolve::Method() const
    {
        if (m_direct) return "bound INTZ depth";
        return m_kind == Kind::Resz ? "RESZ copy" : m_kind == Kind::Nvapi ? "NVAPI copy" : "none";
    }

    void DepthResolve::Probe(IDirect3DDevice9* dev)
    {
        m_kind = Kind::None;
        IDirect3D9* d3d = nullptr;
        D3DDEVICE_CREATION_PARAMETERS cp{};
        D3DDISPLAYMODE mode{};
        D3DADAPTER_IDENTIFIER9 id{};
        if (SUCCEEDED(dev->GetDirect3D(&d3d)) && d3d && SUCCEEDED(dev->GetCreationParameters(&cp)) &&
            SUCCEEDED(dev->GetDisplayMode(0, &mode)))
        {
            if (SUCCEEDED(d3d->CheckDeviceFormat(cp.AdapterOrdinal, cp.DeviceType, mode.Format, D3DUSAGE_RENDERTARGET,
                                                 D3DRTYPE_SURFACE, kResz)))
                m_kind = Kind::Resz;
            else if (SUCCEEDED(d3d->GetAdapterIdentifier(cp.AdapterOrdinal, 0, &id)) && id.VendorId == kNvidia &&
                     SystemD3d9() && LoadNvapi().ok)
                m_kind = Kind::Nvapi;
        }
        SafeRelease(d3d);
    }

    bool DepthResolve::Register(IDirect3DSurface9* source)
    {
        if (source == m_registered) return true;
        const Nvapi& nv = LoadNvapi();
        if (m_registered)
        {
            nv.unregisterResource(m_registered);
            SafeRelease(m_registered);
        }
        else if (nv.registerResource(m_copy) != 0) return false;

        if (nv.registerResource(source) != 0)
        {
            nv.unregisterResource(m_copy);
            return false;
        }
        source->AddRef();
        m_registered = source;
        return true;
    }

    IDirect3DTexture9* DepthResolve::Acquire(IDirect3DDevice9* dev, IDirect3DSurface9* bound, const D3DSURFACE_DESC& desc)
    {
        SafeRelease(m_direct);
        if (desc.MultiSampleType == D3DMULTISAMPLE_NONE && desc.Format == kIntz)
        {
            void* container = nullptr;
            if (SUCCEEDED(bound->GetContainer(kTextureIid, &container)) && container)
            {
                m_direct = static_cast<IDirect3DTexture9*>(container);
                return m_direct;
            }
        }

        if (m_kind == Kind::Unknown) Probe(dev);
        if (m_kind == Kind::None) return nullptr;

        if (m_width != desc.Width || m_height != desc.Height)
        {
            ReleaseCopy();
            m_width = desc.Width;
            m_height = desc.Height;
            m_copyFailed = FAILED(dev->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_DEPTHSTENCIL, kIntz,
                                                     D3DPOOL_DEFAULT, &m_copy, nullptr));
        }
        if (m_copyFailed || !m_copy) return nullptr;

        if (m_kind == Kind::Nvapi)
        {
            if (!Register(bound) ||
                LoadNvapi().stretchRect(dev, bound, nullptr, m_copy, nullptr, D3DTEXF_POINT) != 0)
                return nullptr;
            return m_copy;
        }

        // RESZ: an invisible point, so that the driver has the INTZ texture bound, then the magic point size.
        const float point[3] = { 0.0f, 0.0f, 0.0f };
        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(nullptr);
        dev->SetFVF(D3DFVF_XYZ);
        dev->SetRenderState(D3DRS_ZENABLE, 0);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, 0);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, 0);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
        dev->SetTexture(0, m_copy);
        dev->DrawPrimitiveUP(D3DPT_POINTLIST, 1, point, sizeof(point));
        dev->SetRenderState(D3DRS_POINTSIZE, kReszResolve);
        dev->SetTexture(0, nullptr);
        return m_copy;
    }

    void DepthResolve::Release()
    {
        SafeRelease(m_direct);
        ReleaseCopy();
        m_kind = Kind::Unknown;
    }

    void DepthResolve::ReleaseCopy()
    {
        if (m_registered)
        {
            LoadNvapi().unregisterResource(m_registered);
            LoadNvapi().unregisterResource(m_copy);
            SafeRelease(m_registered);
        }
        SafeRelease(m_copy);
        m_width = m_height = 0;
        m_copyFailed = false;
    }
}
