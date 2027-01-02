// The mask textures of dissolve effects, loaded by the client itself (as WXLApi/GhostHost.cpp loads the ghost overlays).
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRender.h"

#include "Engine/Source/Base/Status.h"
#include "Engine/Source/Gx/CGxDevice/CGxDevice.h"
#include "Engine/Source/Gx/CGxTexFlags.h"
#include "Engine/Source/Gx/Gx.h"
#include "Engine/Source/Services/Texture.h"
#include "Engine/Source/Tempest/CiRect.h"
#include "Engine/Source/WXL/Log.h"

#include <string>
#include <unordered_map>

namespace spellfx::render
{
    void* DecalTexture(const char* path)
    {
        struct Decal { CTexture* tex = nullptr; bool failed = false; };
        static std::unordered_map<std::string, Decal> decals;

        if (!path || !*path) return nullptr;
        Decal& d = decals[path];
        if (d.failed) return nullptr;

        if (!d.tex) {
            CGxTexFlags flags;
            flags.m_filter = GxTex_LinearMipLinear;
            flags.m_wrapU = 0;
            flags.m_wrapV = 0;
            d.tex = TextureCreate(path, flags, &GetGlobalStatusObj(), 0);

            if (!d.tex) {
                d.failed = true;
                wxl::LogCat("SPELLFX", "decal texture '%s' could not be loaded", path);
                return nullptr;
            }
        }

        return TextureGetGxTex(d.tex, 0, nullptr);
    }

    void* MaskTexture(const char* path)
    {
        struct Mask { CTexture* tex = nullptr; CGxTex* gx = nullptr; bool failed = false; };
        static std::unordered_map<std::string, Mask> masks;

        if (!path || !*path) return nullptr;
        Mask& m = masks[path];
        if (m.failed) return nullptr;

        if (!m.tex) {
            CGxTexFlags flags;
            flags.m_filter = GxTex_LinearMipLinear;
            flags.m_wrapU = 1;
            flags.m_wrapV = 1;
            m.tex = TextureCreate(path, flags, &GetGlobalStatusObj(), 0);
        }
        if (m.tex && !m.gx) m.gx = TextureGetGxTex(m.tex, 1, nullptr);     // waits for the file the first time

        if (!m.gx) {
            m.failed = true;
            wxl::LogCat("SPELLFX", "mask texture '%s' could not be loaded", path);
            return nullptr;
        }

        if (!g_theGxDevicePtr->TexIsReadyNow(m.gx)) g_theGxDevicePtr->TexMarkForUpdate(m.gx, CiRect(0, 0, 0, 0), 1);
        return g_theGxDevicePtr->TexIsReadyNow(m.gx) ? m.gx->m_apiSpecificData : nullptr;
    }
}
