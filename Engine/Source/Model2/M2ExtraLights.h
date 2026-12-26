#ifndef ENGINE_SOURCE_MODEL2_M2EXTRALIGHTS_H
#define ENGINE_SOURCE_MODEL2_M2EXTRALIGHTS_H

class CM2Model;

// WXL: point lights for models that have none of their own, taken from their glowing particle emitters.
// [LocalLights] in WXLSetup.ini. Main (render) thread only.
namespace M2ExtraLights {
    void Update(CM2Model* model);   // every frame the model is animated
    void Remove(CM2Model* model);   // the model leaves its scene or is destroyed
}

#endif
