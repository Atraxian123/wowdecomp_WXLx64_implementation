// The screen-space light module's entry points. See Engine/Source/WXL/Sdk/wxl_api.h.

#include "wxl_module.hpp"

#include <cstring>

namespace wxl::screenlights
{
    bool Start(const WxlApi* api);   // ScreenLights.cpp
}

WXL_DEFINE_MODULE_ABI()

WXL_MODULE_API int WxlModuleInit(const WxlApi* api, WxlModuleInfo* info)
{
    if (!api || api->abiVersion != WXL_ABI_VERSION || !WXL_API_HAS(api, iniStamp)) return 1;
    wxl::module::Bind(api);
    if (info)
    {
        std::strncpy(info->name, "screenlights", sizeof(info->name) - 1);
        info->versionMajor = 1;
        info->versionMinor = 0;
    }
    return wxl::screenlights::Start(api) ? 0 : 1;
}

WXL_MODULE_API void WxlModuleShutdown(void) {}
