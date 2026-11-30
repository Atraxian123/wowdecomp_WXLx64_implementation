// The spell visual extra module's entry points. See Engine/Source/WXL/Sdk/wxl_api.h and SpellVisualExtra.md.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "wxl_module.hpp"

#include <cstring>

namespace wxl::spellvisualextra
{
    bool Start();   // SpellVisualExtra.cpp: reads [SpellVisualExtra] and the sidecar, registers the per-frame tick
    void Stop();    // unregisters the tick
}

WXL_DEFINE_MODULE_ABI()

WXL_MODULE_API int WxlModuleInit(const WxlApi* api, WxlModuleInfo* info)
{
    // setSpellVisualTicker is the last member of the engine access added for this module; the spell area members it also
    // reads (casters, pending casts, effects, object pose) come before it, so its presence means all of them are.
    if (!api || api->abiVersion != WXL_ABI_VERSION || !WXL_API_HAS(api, setSpellVisualTicker)) return 1;
    wxl::module::Bind(api);
    if (info)
    {
        std::strncpy(info->name, "spellvisualextra", sizeof(info->name) - 1);
        info->versionMajor = 1;
        info->versionMinor = 0;
    }
    return wxl::spellvisualextra::Start() ? 0 : 1;
}

WXL_MODULE_API void WxlModuleShutdown(void)
{
    wxl::spellvisualextra::Stop();
}
