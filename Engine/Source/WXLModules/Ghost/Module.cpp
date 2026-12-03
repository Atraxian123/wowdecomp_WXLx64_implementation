// The ghost module's entry points. See Engine/Source/WXL/Sdk/wxl_api.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "wxl_module.hpp"

#include <cstring>

namespace wxl::ghost
{
    bool Start();   // Ghost.cpp: reads [Ghost] and subscribes when Enabled=1
}

WXL_DEFINE_MODULE_ABI()

WXL_MODULE_API int WxlModuleInit(const WxlApi* api, WxlModuleInfo* info)
{
    // ghostModelBoundsZ is the last of the ghost members: its presence means all of them are (and modelInfo, which the parent walk uses)
    if (!api || api->abiVersion != WXL_ABI_VERSION || !WXL_API_HAS(api, ghostModelBoundsZ) || !api->modelInfo) return 1;
    wxl::module::Bind(api);
    if (info)
    {
        std::strncpy(info->name, "ghost", sizeof(info->name) - 1);
        info->versionMajor = 1;
        info->versionMinor = 0;
    }
    return wxl::ghost::Start() ? 0 : 1;
}

WXL_MODULE_API void WxlModuleShutdown(void)
{
    const WxlApi* api = wxl::module::Api();
    if (api && WXL_API_HAS(api, ghostModelBoundsZ)) api->ghostSetRendererActive(0);     // the renderer is gone: the client names batches as it always did
}
