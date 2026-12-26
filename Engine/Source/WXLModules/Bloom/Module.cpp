// The bloom module's entry points. See Engine/Source/WXL/Sdk/wxl_api.h.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)

#include "wxl_module.hpp"

#include <cstring>

namespace wxl::bloom
{
    bool Start(const WxlApi* api);   // Bloom.cpp
}

WXL_DEFINE_MODULE_ABI()

WXL_MODULE_API int WxlModuleInit(const WxlApi* api, WxlModuleInfo* info)
{
    if (!api || api->abiVersion != WXL_ABI_VERSION || !WXL_API_HAS(api, iniStamp)) return 1;
    wxl::module::Bind(api);
    if (info)
    {
        std::strncpy(info->name, "bloom", sizeof(info->name) - 1);
        info->versionMajor = 1;
        info->versionMinor = 0;
    }
    // Stays loaded while [Bloom] Enabled=0, so that it can be switched on without a restart.
    return wxl::bloom::Start(api) ? 0 : 1;
}

WXL_MODULE_API void WxlModuleShutdown(void) {}
