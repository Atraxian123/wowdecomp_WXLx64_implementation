#ifndef WOW_SOURCE_WORLDCLIENT_VIEWDISTANCE_H
#define WOW_SOURCE_WORLDCLIENT_VIEWDISTANCE_H

#include <cstdint>

// WXL: how far the world is drawn, from [ViewDistance] in WXLSetup.ini. Every function returns what it was given while
// the section is off, so the client's own video settings then apply unchanged.
namespace ViewDistance {
    // Once per world frame: applies the section again after the ini was saved or overridden from the console.
    void Update();

    float FarClip(float gameValue);                 // terrain, WMOs, object streaming
    float ModelScale();                             // multiplies the distances at which M2 doodads fade out
    float ClutterDistance(float gameValue);         // groundEffectDist
    int32_t ClutterDensity(int32_t gameValue);      // groundEffectDensity
    uint32_t ClutterBufferPairs(float distance);    // vertex/index buffer pairs kept for ground clutter
    // How much to push the outdoor fog end out, so the added distance is not hidden behind it.
    float FogScale(float farClip, float gameFarClip);
}

#endif
