#include "Engine/Source/Model2/M2ExtraLights.h"

#include "Engine/Source/BlizzardCore/SFile2-Core.h"
#include "Engine/Source/Model2/M2Data.h"
#include "Engine/Source/Model2/M2Light.h"
#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Model2/M2Scene.h"
#include "Engine/Source/Model2/M2Shared.h"
#include "Engine/Source/Services/ParticleSystem2.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The light of a model is worked out from its own particle emitters. An emitter glows when it is unlit (M2 particle
// flag 0x1 clear) and, unless [LocalLights] AdditiveOnly=0, additive. Its colour is the particle's colour track (or the
// ParticleColor.dbc replacement) times the colour of its texture; its strength follows opacity, size and particle count.
namespace {
    struct Rgb {
        float r = 1.0f, g = 1.0f, b = 1.0f;
    };

    struct Source {
        uint32_t emitter;
        Rgb texture;
        Rgb track;          // 0..1, mean over the particle's life, weighted by its opacity
        float opacity;      // 0..1
        float size;         // half size, model units
    };

    struct Entry {
        uint32_t version = 0;
        std::vector<Source> sources;
        std::unique_ptr<CM2Light> light;
    };

    struct State {
        uint32_t generation = ~0u;
        uint32_t version = 0;
        bool enabled = false;
        bool additiveOnly = true;
        bool log = false;
        float distance = 0.0f;     // 0: every loaded model
        float intensity = 1.0f;
        float radius = 1.0f;
        float flicker = 0.15f;
        std::unordered_map<CM2Model*, Entry> models;
        std::unordered_map<std::string, Rgb> textures;
        std::unordered_set<std::string> excluded;       // file names from the client, without extension
        std::vector<std::string> excludedParts;         // [LocalLights] Exclude
    };

    // Never destroyed: a static destructor would unlink lights from a scene that is already gone.
    State& GetState() {
        static State* state = new State();
        return *state;
    }

    std::string Lower(const char* text) {
        std::string out = text;
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c == '/') c = '\\';
        }
        return out;
    }

    // Lower case and without extension: the DBCs name .mdx files that load as .m2.
    std::string Stem(const char* fileName) {
        std::string out = Lower(fileName);
        const size_t dot = out.find_last_of('.');
        if (dot != std::string::npos && out.find('\\', dot) == std::string::npos) out.resize(dot);
        return out;
    }

    bool IsExcluded(const State& s, const char* fileName) {
        if (s.excluded.count(Stem(fileName))) return true;

        const std::string name = Lower(fileName);
        for (const std::string& part : s.excludedParts) {
            if (name.find(part) != std::string::npos) return true;
        }
        return false;
    }

    void Refresh(State& s) {
        const uint32_t generation = wxl::ini::Generation();
        if (generation == s.generation) return;

        s.generation = generation;
        s.version++;
        s.enabled = wxl::ini::GetBool("LocalLights", "Enabled", false);
        s.additiveOnly = wxl::ini::GetBool("LocalLights", "AdditiveOnly", true);
        s.log = wxl::ini::GetBool("LocalLights", "Log", false);
        s.distance = std::max(wxl::ini::GetFloat("LocalLights", "Distance", 0.0f), 0.0f);
        s.intensity = std::clamp(wxl::ini::GetFloat("LocalLights", "Intensity", 1.0f), 0.0f, 8.0f);
        s.radius = std::clamp(wxl::ini::GetFloat("LocalLights", "Radius", 1.0f), 0.1f, 4.0f);
        s.flicker = std::clamp(wxl::ini::GetFloat("LocalLights", "Flicker", 0.15f), 0.0f, 1.0f);

        char list[512] = {};
        if (!wxl::ini::GetString("LocalLights", "Exclude", list, sizeof(list))) std::strcpy(list, "footstep,breath");

        s.excludedParts.clear();
        const std::string parts = Lower(list);
        for (size_t at = 0; at < parts.size(); ) {
            size_t end = parts.find(',', at);
            if (end == std::string::npos) end = parts.size();
            const size_t first = parts.find_first_not_of(" \t", at), last = parts.find_last_not_of(" \t", end - 1);
            if (first < end) s.excludedParts.push_back(parts.substr(first, last - first + 1));
            at = end + 1;
        }

        if (!s.enabled) s.models.clear();   // ~CM2Light unlinks
    }

    uint32_t U32(const std::vector<uint8_t>& d, size_t at) {
        uint32_t v = 0;
        if (at + 4 <= d.size()) std::memcpy(&v, d.data() + at, 4);
        return v;
    }

    // Colour of a BLP2 texture as it shows when drawn: bright, opaque texels count most, so the black surround of a
    // flame sprite does not darken it. White when the file cannot be read or decoded.
    Rgb BlpColor(const std::vector<uint8_t>& d) {
        if (d.size() < 148 || std::memcmp(d.data(), "BLP2", 4) != 0) return Rgb();

        const uint8_t encoding = d[8], alphaEncoding = d[10];
        uint32_t width = U32(d, 12), height = U32(d, 16), level = 0;

        // The first mip no larger than 32 pixels, or the smallest there is.
        while (level < 15 && std::max(width, height) > 32 && U32(d, 84 + 4 * (level + 1))) {
            level++;
            width = std::max(width / 2, 1u);
            height = std::max(height / 2, 1u);
        }

        const size_t offset = U32(d, 20 + 4 * level), size = U32(d, 84 + 4 * level);
        if (!size || offset + size > d.size()) return Rgb();

        double sum[3] = {}, total = 0.0;
        auto add = [&](float r, float g, float b, float a) {
            const float high = std::max(r, std::max(g, b));
            const double w = static_cast<double>(high) * high * a;
            sum[0] += r * w;
            sum[1] += g * w;
            sum[2] += b * w;
            total += w;
        };

        const uint8_t* p = d.data() + offset;

        if (encoding == 1 && d.size() >= 148 + 1024) {          // palette (BGRA), one index per texel
            const size_t count = std::min<size_t>(size, static_cast<size_t>(width) * height);
            for (size_t i = 0; i < count; i++) {
                const uint8_t* c = d.data() + 148 + 4 * p[i];
                add(c[2] / 255.0f, c[1] / 255.0f, c[0] / 255.0f, 1.0f);
            }
        } else if (encoding == 2) {                             // DXT: the two end colours of every block
            const size_t block = alphaEncoding == 0 ? 8 : 16;
            for (size_t i = 0; i + block <= size; i += block) {
                const uint8_t* c = p + i + block - 8;
                for (int k = 0; k < 2; k++) {
                    const uint32_t v = c[2 * k] | (c[2 * k + 1] << 8);
                    add(((v >> 11) & 31) / 31.0f, ((v >> 5) & 63) / 63.0f, (v & 31) / 31.0f, 1.0f);
                }
            }
        } else if (encoding == 3) {                             // BGRA8
            for (size_t i = 0; i + 4 <= size; i += 4) {
                add(p[i + 2] / 255.0f, p[i + 1] / 255.0f, p[i] / 255.0f, p[i + 3] / 255.0f);
            }
        }

        if (total <= 0.0) return Rgb();

        return Rgb{ static_cast<float>(sum[0] / total), static_cast<float>(sum[1] / total), static_cast<float>(sum[2] / total) };
    }

    Rgb TextureColor(State& s, const std::string& name) {
        auto found = s.textures.find(name);
        if (found != s.textures.end()) return found->second;

        Rgb color;
        SFileImpl* file = nullptr;

        if (SFileOpenFile(name.c_str(), &file) && file) {
            const uint32_t size = SFileGetFileSize(file, nullptr);
            if (size > 0 && size < 4u * 1024 * 1024) {
                std::vector<uint8_t> data(size);
                if (SFileReadFile(file, data.data(), size, nullptr, nullptr, 0)) color = BlpColor(data);
            }
            SFileCloseFile(file);
        }

        s.textures.emplace(name, color);
        return color;
    }

    void FindSources(State& s, CM2Model* model, std::vector<Source>& out) {
        M2Data* data = model->m_shared->m_data;

        // Models with light records are already lit by the client.
        if (data->m_lights.m_count) return;

        if (IsExcluded(s, model->m_shared->m_fileName)) return;

        for (uint32_t i = 0; i < data->m_particles.m_count; i++) {
            M2Particle& particle = data->m_particles[i];

            const bool unlit = !(particle.m_flags & 0x1);
            const bool additive = particle.m_blendMode == 3 || particle.m_blendMode == 4 || particle.m_blendMode == 7;
            if (!unlit || (s.additiveOnly && !additive)) continue;

            Source source;
            source.emitter = i;

            const uint32_t alphas = particle.m_alphaTrack.m_values.m_count;
            float alphaSum = 0.0f, alphaPeak = 0.0f;
            for (uint32_t k = 0; k < alphas; k++) {
                const float a = std::max(particle.m_alphaTrack.m_values[k].m_value / 32767.0f, 0.0f);
                alphaSum += a;
                alphaPeak = std::max(alphaPeak, a);
            }
            source.opacity = alphas ? std::min(0.5f * (alphaSum / alphas + alphaPeak), 1.0f) : 1.0f;

            const uint32_t colors = particle.m_colorTrack.m_values.m_count;
            if (colors) {
                float sum[3] = {}, total = 0.0f;
                for (uint32_t k = 0; k < colors; k++) {
                    float w = 1.0f;
                    if (alphas == colors) w = std::max(particle.m_alphaTrack.m_values[k].m_value / 32767.0f, 0.0f) + 0.001f;
                    const C3Vector& c = particle.m_colorTrack.m_values[k];
                    sum[0] += c.x * w;
                    sum[1] += c.y * w;
                    sum[2] += c.z * w;
                    total += w;
                }
                source.track = Rgb{ sum[0] / total / 255.0f, sum[1] / total / 255.0f, sum[2] / total / 255.0f };
            }

            const uint32_t scales = particle.m_scaleTrack.m_values.m_count;
            float scaleSum = 0.0f;
            for (uint32_t k = 0; k < scales; k++) {
                scaleSum += 0.5f * (particle.m_scaleTrack.m_values[k].x + particle.m_scaleTrack.m_values[k].y);
            }
            source.size = scales ? scaleSum / scales : 0.2f;

            // Multi-textured particles pack three indices into the field; the first is enough for a colour.
            uint32_t texture = particle.m_textureIndex;
            if (texture >= data->m_textures.m_count) texture &= 0x1F;
            if (texture < data->m_textures.m_count && data->m_textures[texture].m_filename.m_count > 1) {
                source.texture = TextureColor(s, data->m_textures[texture].m_filename.Data());
            }

            out.push_back(source);
        }

        if (s.log && !out.empty()) {
            wxl::LogCat("LIGHTS", "%s: %u glowing emitters", model->m_shared->m_fileName, static_cast<unsigned>(out.size()));
        }
    }

    // Models with nothing to glow are remembered too, so each is examined once per reload.
    Entry& Prepare(State& s, CM2Model* model) {
        Entry& e = s.models[model];

        if (e.version != s.version) {
            e.version = s.version;
            e.sources.clear();
            e.light.reset();
            FindSources(s, model, e.sources);

            if (!e.sources.empty()) {
                e.light = std::make_unique<CM2Light>();
                e.light->Initialize(model->m_scene);
            }
        }

        return e;
    }
}

// The client only animates a model that is in view (or within 10 yards), and lights are updated by animating. So
// every loaded model that gives light is put back on the animation list, wherever the camera points.
void M2ExtraLights::KeepAnimating(CM2Scene* scene, const C3Vector& cameraPos) {
    State& s = GetState();
    Refresh(s);

    if (!s.enabled) return;

    for (CM2Model* model = scene->m_modelList; model; model = model->m_sceneNext) {
        if (!(model->m_fFlags & 1)) continue;          // still loading

        CM2Model* root = model;
        while (root->m_attachParent) root = root->m_attachParent;

        if (!(root->m_fFlags & 0x8000)) continue;      // never placed in the world

        if (s.distance > 0.0f) {
            const float x = root->m_worldTransform.d0 - cameraPos.x;
            const float y = root->m_worldTransform.d1 - cameraPos.y;
            const float z = root->m_worldTransform.d2 - cameraPos.z;
            if (x * x + y * y + z * z > s.distance * s.distance) continue;
        }

        // Own light records are lit by the client; the others by their particles.
        if (model->m_shared->m_data->m_lights.m_count || !Prepare(s, model).sources.empty()) {
            root->SetAnimating(1);
        }
    }
}

void M2ExtraLights::Exclude(const char* fileName) {
    State& s = GetState();

    // A new name makes every model be examined again.
    if (fileName && s.excluded.insert(Stem(fileName)).second) s.version++;
}

void M2ExtraLights::Update(CM2Model* model) {
    State& s = GetState();
    Refresh(s);

    if (!s.enabled || !model->m_scene) return;

    Entry& e = Prepare(s, model);

    if (e.sources.empty()) return;

    // One light for the whole model, so a torch with four emitters takes one of the few light slots, not four.
    const float scale = std::sqrt(model->m_matrixF4.a0 * model->m_matrixF4.a0 + model->m_matrixF4.a1 * model->m_matrixF4.a1
                                  + model->m_matrixF4.a2 * model->m_matrixF4.a2);
    float total = 0.0f, area = 0.0f, color[3] = {}, position[3] = {};

    for (const Source& source : e.sources) {
        const M2ModelParticle& particle = model->m_particles[source.emitter];
        if (!particle.m_emitting) continue;

        CParticleEmitter2* emitter = model->m_particleEmitters[source.emitter];
        Rgb track = source.track;

        if (emitter->m_flags & 0x10) {      // recoloured through ParticleColor.dbc
            CImVector c0, c1, c2;
            emitter->GetReplacementColors(c0, c1, c2);
            track = Rgb{ (c0.r + c1.r + c2.r) / 765.0f, (c0.g + c1.g + c2.g) / 765.0f, (c0.b + c1.b + c2.b) / 765.0f };
        }

        const float alive = std::max(particle.m_emissionRateTrack.m_currentValue * particle.m_lifeTrack.m_currentValue, 1.0f);
        const float size = source.size * scale;
        const float cover = std::min(alive, 100.0f) * size * size;

        if (cover < 0.01f) continue;        // a few tiny sparks light nothing

        const float weight = source.opacity * std::min(std::sqrt(cover), 1.0f);
        const float r = track.r * source.texture.r, g = track.g * source.texture.g, b = track.b * source.texture.b;

        color[0] += r * weight;
        color[1] += g * weight;
        color[2] += b * weight;

        const C3Vector at = model->m_shared->m_data->m_particles[source.emitter].m_position
                            * model->m_boneMatrices[model->m_shared->m_data->m_particles[source.emitter].m_boneIndex]
                            * model->m_scene->m_viewInv;
        position[0] += at.x * weight;
        position[1] += at.y * weight;
        position[2] += at.z * weight;

        total += weight;
        area += cover;
    }

    CM2Light& light = *e.light;
    const float high = std::max(color[0], std::max(color[1], color[2]));

    if (total <= 0.0f || high <= 0.0f) {
        light.SetVisible(0);
        return;
    }

    // m_fadeAlpha is how far a prop has faded out with distance. The light must not fade with it, so it is divided out
    // of the model's opacity; what is left is the model's own transparency.
    const float alpha = model->m_fadeAlpha > 0.01f ? std::min(model->m_effectiveAlpha / model->m_fadeAlpha, 1.0f) : 1.0f;

    // Hue at full brightness; how dark the particles are (high / total) dims the light instead.
    float strength = std::min(total * 1.5f, 1.8f) * (high / total) * s.intensity * alpha;

    if (s.flicker > 0.0f) {
        using namespace std::chrono;
        const double t = duration<double>(steady_clock::now().time_since_epoch()).count();
        const double phase = (reinterpret_cast<uintptr_t>(model) >> 4) % 628 / 100.0;
        const double wave = 0.6 * std::sin(t * 11.0 + phase) + 0.4 * std::sin(t * 23.0 + phase * 3.0);
        strength *= static_cast<float>(1.0 - s.flicker * (0.5 + 0.5 * wave));
    }

    light.m_dirColor = C3Vector(color[0] / high * strength, color[1] / high * strength, color[2] / high * strength);

    // About 5% of full brightness is left at the radius.
    const float radius = std::clamp((4.0f + 6.0f * std::sqrt(area)) * s.radius, 2.0f, 30.0f);
    light.m_constantAttenuation = 1.0f;
    light.m_linearAttenuation = 0.0f;
    light.m_quadraticAttenuation = 19.0f / (radius * radius);

    light.SetPosition(C3Vector(position[0] / total, position[1] / total, position[2] / total));
    light.SetVisible(1);

    // A light not stamped this frame is dropped by CM2Scene::SelectLights, so hidden models go dark by themselves.
    light.m_stamp = model->m_scene->m_frameStamp;
}

void M2ExtraLights::Remove(CM2Model* model) {
    GetState().models.erase(model);
}
