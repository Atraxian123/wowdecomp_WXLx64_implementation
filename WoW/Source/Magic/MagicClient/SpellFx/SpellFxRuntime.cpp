#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRuntime.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxDispatcher.h"

#include "Engine/Source/Storm/H/storm.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/DB/Rec/SpellVisualEffectNameRec.h"
#include "WoW/Source/DB/Rec/SpellVisualKitRec.h"
#include "WoW/Source/Object/ObjectClient/Effect_C.h"
#include "WoW/Source/Object/ObjectClient/Object_C.h"
#include "WoW/Source/ObjectMgrClient/ObjectMgrClient.h"
#include "WoW/Source/SoundInterface/SoundInterface2.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <list>
#include <memory>
#include <unordered_map>

namespace spellfx
{
    namespace
    {
        constexpr uint32_t kRecs = 4096;
        constexpr int32_t kRecIdBase = 0x40000000;     // far above any SpellVisualEffectName.dbc id

        struct Playing
        {
            bool sound = false;
            uint64_t unit = 0;
            uint32_t spellId = 0;
            uint32_t rec = 0;
            int attachment = 0;
            SE2SoundKitObject* object = nullptr;
        };

        class ClientBackend : public Backend
        {
        public:
            // Every model gets a record with its own id, so one effect never replaces another (CEffect::DestroyMatchingEffects).
            uint32_t StartModel(const ModelRequest& r) override
            {
                uint32_t slot = m_nextRec++ % kRecs;
                for (uint32_t i = 0; i < kRecs && m_live[slot]; ++i) slot = m_nextRec++ % kRecs;

                SpellVisualEffectNameRec& rec = m_recs[slot];
                memset(&rec, 0, sizeof(rec));
                rec.m_id = kRecIdBase + static_cast<int32_t>(slot);
                rec.m_name = "SpellFx";
                rec.m_fileName = r.path;
                rec.m_scale = r.scale;
                rec.m_minAllowedScale = 0.01f;
                rec.m_maxAllowedScale = 100.0f;

                const uint32_t flags = r.once ? 0x20u : 0u;
                void (*callback)(CM2Model*, uint32_t, uint32_t, int32_t, uint32_t, uint64_t) = r.once ? &CGObject_C::EffectOnceHandler : nullptr;

                if (r.unit) {
                    WOWGUID guid{ r.unit };
                    if (!ClntObjMgrObjectPtr(guid, TYPEMASK_OBJECT, __FILE__, __LINE__)) return 0;
                    CEffect* effect = new (SMemAlloc(sizeof(CEffect), __FILE__, __LINE__, 0)) CEffect();
                    effect->AddEffect(r.attachment, r.spellId, nullptr, &rec, &guid, &guid, flags, callback, nullptr, 0, nullptr);
                    effect->Release();
                } else {
                    const C3Vector at(r.position[0], r.position[1], r.position[2]);
                    CEffect* effect = new (SMemAlloc(sizeof(CEffect), __FILE__, __LINE__, 0)) CEffect();
                    effect->InitAtPosition(r.spellId, nullptr, &rec, flags, callback, &at, 0, WOWGUID{ 0 });
                    effect->Release();
                }

                if (r.once) return 0;
                m_live[slot] = true;
                Playing p;
                p.unit = r.unit; p.spellId = r.spellId; p.rec = slot; p.attachment = r.attachment;
                m_playing[++m_next] = p;
                return m_next;
            }

            uint32_t StartSound(const SoundRequest& r) override
            {
                const bool loops = SI2::IsSoundKitLooping(r.soundId) != 0;
                if (loops && r.once) {
                    wxl::LogCat("SPELLFX", "sound %u loops but its row has no end event: not played (spell %u)", r.soundId, r.spellId);
                    return 0;
                }

                C3Vector at(r.position[0], r.position[1], r.position[2]);
                if (r.unit) {
                    CGObject_C* object = ClntObjMgrObjectPtr(WOWGUID{ r.unit }, TYPEMASK_OBJECT, __FILE__, __LINE__);
                    if (!object) return 0;
                    at = object->GetPosition();
                } else if (!r.hasPosition) {
                    return 0;
                }

                for (auto it = m_oneShots.begin(); it != m_oneShots.end();) {
                    if (SI2::IsPlaying(&*it)) ++it; else it = m_oneShots.erase(it);
                }

                std::list<SE2SoundKitObject>& owner = r.once ? m_oneShots : m_held;
                owner.emplace_back();
                SE2SoundKitObject* sound = &owner.back();

                SE2SoundKitProperties properties;
                properties.ResetToDefaults();
                properties.m_loopMode = loops ? 1 : 2;
                SI2::PlaySoundKit(static_cast<int32_t>(r.soundId), &at, sound, &properties, 0, nullptr, 1, 0);
                if (r.unit) SI2::AttachToObject(sound, WOWGUID{ r.unit });

                if (r.once) return 0;
                Playing p;
                p.sound = true; p.object = sound;
                m_playing[++m_next] = p;
                return m_next;
            }

            void Stop(uint32_t handle) override
            {
                auto it = m_playing.find(handle);
                if (it == m_playing.end()) return;
                const Playing p = it->second;
                m_playing.erase(it);

                if (p.sound) {
                    SI2::StopSound(p.object, 0, 0.15f, 1);
                    for (auto s = m_held.begin(); s != m_held.end(); ++s) {
                        if (&*s == p.object) { m_held.erase(s); break; }
                    }
                    return;
                }

                m_live[p.rec] = false;
                if (p.unit) {
                    if (CGObject_C* object = ClntObjMgrObjectPtr(WOWGUID{ p.unit }, TYPEMASK_OBJECT, __FILE__, __LINE__)) {
                        CEffect::DestroyMatchingEffects(object, &m_recs[p.rec], p.attachment, static_cast<int32_t>(p.spellId), 0, nullptr);
                    }
                } else {
                    CEffect::WxlDestroyOrphans(&m_recs[p.rec]);
                }
            }

            uint32_t Random() override { return static_cast<uint32_t>(rand()); }

        private:
            SpellVisualEffectNameRec m_recs[kRecs] = {};
            bool m_live[kRecs] = {};
            uint32_t m_nextRec = 0;
            uint32_t m_next = 0;
            std::unordered_map<uint32_t, Playing> m_playing;
            std::list<SE2SoundKitObject> m_held, m_oneShots;
        };

        std::string ReadFile(const std::string& folder, const char* name)
        {
            std::ifstream in(folder + "/" + name, std::ios::binary);
            if (!in) {
                wxl::LogCat("SPELLFX", "%s/%s not found", folder.c_str(), name);
                return std::string();
            }
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }

        // Loaded at first use; null when [SpellFx] Enabled=0.
        Dispatcher* Get()
        {
            static ClientBackend* backend = nullptr;
            static std::unique_ptr<Dispatcher> dispatcher;
            static bool tried = false;

            if (!tried) {
                tried = true;
                if (wxl::ini::GetBool("SpellFx", "Enabled", true)) {
                    const std::string folder = wxl::ini::GetText("SpellFx", "Folder", "SpellFx");
                    Data data = LoadData([&](const char* name) { return ReadFile(folder, name); });
                    wxl::LogCat("SPELLFX", "loaded %u spells, %u kits", static_cast<uint32_t>(data.spells.size()), static_cast<uint32_t>(data.kits.size()));
                    backend = new ClientBackend();
                    dispatcher.reset(new Dispatcher(std::move(data), *backend));
                }
            }

            return dispatcher.get();
        }

        void OnHubEvent(Event event, const Context& c, void*)
        {
            if (Dispatcher* d = Get()) d->OnEvent(event, c);
        }
    }

    void AttachRuntime(Hub& hub) { hub.Subscribe(&OnHubEvent, nullptr); }

    bool SuppressStock(uint32_t spellId)
    {
        Dispatcher* d = Get();
        return d && d->Handles(spellId) && wxl::ini::GetBool("SpellFx", "SuppressStock", true);
    }

    const SpellVisualKitRec* StripKit(const SpellVisualKitRec* kit)
    {
        // cached: effects may keep the pointer
        static std::unordered_map<int32_t, SpellVisualKitRec> stripped;
        if (!kit) return nullptr;

        auto it = stripped.find(kit->m_id);
        if (it != stripped.end()) return &it->second;

        SpellVisualKitRec copy = *kit;
        copy.m_headEffect = copy.m_chestEffect = copy.m_baseEffect = 0;
        copy.m_leftHandEffect = copy.m_rightHandEffect = copy.m_breathEffect = 0;
        copy.m_leftWeaponEffect = copy.m_rightWeaponEffect = copy.m_worldEffect = 0;
        copy.m_specialEffect[0] = copy.m_specialEffect[1] = copy.m_specialEffect[2] = 0;
        copy.m_soundID = 0;
        copy.m_shakeID = 0;
        for (int i = 0; i < 4; ++i) copy.m_charProc[i] = -1;    // 0 is a real procedure (chain effect)
        return &stripped.emplace(kit->m_id, copy).first->second;
    }

    std::vector<LaunchMissile> MissilesFor(uint64_t caster, uint32_t spellId)
    {
        std::vector<LaunchMissile> out;
        Dispatcher* d = Get();
        if (!d || !d->Handles(spellId)) return out;

        for (const MissileRow& row : d->Missiles(caster, spellId)) {
            if (const EffectName* name = d->FindEffectName(row.effectName)) out.push_back({ row, name->path.c_str(), name->scale });
        }

        return out;
    }

    void RuntimeDropUnit(uint64_t unit) { if (Dispatcher* d = Get()) d->DropUnit(unit); }
    void RuntimeReset() { if (Dispatcher* d = Get()) d->Reset(); }
}
