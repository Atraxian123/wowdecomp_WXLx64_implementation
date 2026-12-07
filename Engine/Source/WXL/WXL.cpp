#include "Engine/Source/WXL/WXL.h"
#include "Engine/Source/WXL/Crash.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "Engine/Source/WXL/Profiler.h"

namespace wxl
{
    void InitModules()
    {
        wxl::ini::Load(); // WXLSetup.ini is read here, once; every module reads its settings from that copy
        wxl::Log("InitModules: WXL core starting (event bus, storage layer, BLP transform)");
        wxl::InstallCrashLogger();
        wxl::profiler::Start(); // [Profiler] Enabled=1 in WXLSetup.ini: samples this (the main) thread
        // In-tree modules are constructed here, e.g. equip extension:
        //     static wxl::scripts::equipextension::EquipExtension s_equip;
    }
}
