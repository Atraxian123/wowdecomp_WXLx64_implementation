#ifndef ENGINE_SOURCE_MODEL2_M2EXTRALIGHTS_H
#define ENGINE_SOURCE_MODEL2_M2EXTRALIGHTS_H

class C3Vector;
class CM2Model;
class CM2Scene;

// WXL: point lights for models that have none of their own, taken from their glowing particle emitters.
// [LocalLights] in WXLSetup.ini. Main (render) thread only.
namespace M2ExtraLights {
    // Models of this file never light from their particles: ground spray, splashes and the like.
    void Exclude(const char* fileName);

    void KeepAnimating(CM2Scene* scene, const C3Vector& cameraPos);   // each frame, before models animate
    void Update(CM2Model* model);   // every frame the model is animated
    void Remove(CM2Model* model);   // the model leaves its scene or is destroyed
}

#endif
