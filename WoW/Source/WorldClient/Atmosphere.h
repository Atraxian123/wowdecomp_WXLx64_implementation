#ifndef WOW_SOURCE_WORLDCLIENT_ATMOSPHERE_H
#define WOW_SOURCE_WORLDCLIENT_ATMOSPHERE_H

#include <cstdint>

namespace DayNight { class CurrentLight; }

// WXL: live tuning of the outdoor fog and light the client blends from Light.dbc.
// [Atmosphere] in WXLSetup.ini, with per-zone overrides in [Atmosphere.Zone.<AreaTable id>].
namespace Atmosphere {
    // Call each frame on the freshly blended bands, before anything reads them.
    void Grade(DayNight::CurrentLight& bands, uint32_t zoneId, float deltaSec);
    // Call on the fog range worked out from those bands.
    void Range(float& start, float& end);
    // Volumetric fog was drawn this frame: the next ranges keep the client's fog only at their far edge.
    void VolumetricFogDrawn();
}

#endif
