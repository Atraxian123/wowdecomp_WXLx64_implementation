#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRuntime.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxDispatcher.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxRender.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxDecals.h"

#include "Engine/Source/Model2/M2Model.h"
#include "Engine/Source/Storm/H/storm.h"
#include "Engine/Source/WXL/Ini.h"
#include "Engine/Source/WXL/Log.h"
#include "WoW/Source/DB/DBClient/DBClient.h"
#include "WoW/Source/DB/Rec/SpellRadiusRec.h"
#include "WoW/Source/DB/Rec/SpellRec.h"
#include "WoW/Source/DB/Rec/SpellVisualEffectNameRec.h"
#include "WoW/Source/DB/Rec/SpellVisualKitRec.h"
#include "WoW/Source/Magic/MagicClient/SpellVisuals.h"
#include "WoW/Source/Object/ObjectClient/Effect_C.h"
#include "WoW/Source/Object/ObjectClient/Object_C.h"
#include "WoW/Source/Object/ObjectClient/Unit_C.h"
#include "WoW/Source/Object/ObjectClient/AuraData.h"
#include "WoW/Source/Object/ObjectClient/Player_C.h"
#include "WoW/Source/Object/ObjectClient/VisibleItem_C.h"
#include "WoW/Source/Ui/GameUI.h"
#include "WoW/Source/ObjectMgrClient/ObjectMgrClient.h"
#include "WoW/Source/SoundInterface/SoundInterface2.h"
#include "WoW/Source/Ui/WorldFrame.h"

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
            int proc = -1;                          // >= 0: a procedure
            const SpellVisualKitRec* kit = nullptr;
        };

        // looks share the handle numbers of the backend: this bit tells them apart
        constexpr uint32_t kLookHandle = 0x80000000u;

        constexpr uint32_t kDecalHandle = 0x40000000u;
        constexpr uint32_t kBeams = 256;

        // held screen effects, oldest first; the newest wins
        struct Screen { uint32_t handle; int32_t id; };
        std::vector<Screen> s_screen;

        // held animations, oldest first; the newest one of a unit wins
        struct Held { uint32_t handle; uint64_t unit; uint32_t animationId; };
        std::vector<Held> s_held;

        CGUnit_C* FindUnit(uint64_t guid)
        {
            return static_cast<CGUnit_C*>(ClntObjMgrObjectPtr(WOWGUID{ guid }, TYPEMASK_UNIT, __FILE__, __LINE__));
        }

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

            // Runs the client's own procedure code on a kit that holds only this one slot.
            uint32_t StartProcedure(const ProcedureRequest& r) override
            {
                const Procedure& p = r.procedure;

                // these last until removed, so a row without an end event would leave them on the unit
                const bool lasting = p.proc == 0 || p.proc == 1 || p.proc == 11 || p.proc == 12 || p.proc == 14 || p.proc == 16 || p.proc == 17;
                if (lasting && r.once) {
                    wxl::LogCat("SPELLFX", "procedure %u needs a row with an end event: not played (spell %u)", p.id, r.spellId);
                    return 0;
                }

                CGUnit_C* unit = static_cast<CGUnit_C*>(ClntObjMgrObjectPtr(WOWGUID{ r.unit }, TYPEMASK_UNIT, __FILE__, __LINE__));
                SpellRec spell;
                memset(&spell, 0, sizeof(spell));
                if (!unit || !g_spellDB.GetRecord(static_cast<int32_t>(r.spellId), &spell)) return 0;

                SpellVisualKitRec& kit = m_procKits[p.id];     // map nodes do not move: effects keep the pointer
                memset(&kit, 0, sizeof(kit));
                kit.m_id = kRecIdBase + static_cast<int32_t>(p.id);
                for (int i = 0; i < 4; ++i) kit.m_charProc[i] = -1;
                kit.m_charProc[0] = p.proc;
                kit.m_charParamZero[0] = p.param[0];
                kit.m_charParamOne[0] = p.param[1];
                kit.m_charParamTwo[0] = p.param[2];
                kit.m_charParamThree[0] = p.param[3];

                unit->CreateProceduralEffect(&spell, nullptr, &kit, 0, 0, WOWGUID{ r.unit });

                if (r.once) return 0;
                Playing held;
                held.unit = r.unit; held.spellId = r.spellId; held.proc = p.proc; held.kit = &kit;
                m_playing[++m_next] = held;
                return m_next;
            }

            uint32_t StartAnimation(const AnimationRequest& r) override
            {
                CGUnit_C* unit = FindUnit(r.unit);
                if (!unit) return 0;

                if (r.once) {
                    unit->PlayBaseAnimation(r.animationId, 0);
                    return 0;
                }

                s_held.push_back({ ++m_next, r.unit, r.animationId });
                unit->UpdateBaseAnimation(0, -1);
                return m_next;
            }

            // The client's chain lightning, owned by an effect with a kit of its own so it can be stopped alone.
            uint32_t StartBeam(const BeamRequest& r) override
            {
                CGUnit_C* caster = FindUnit(r.caster);
                if (!caster) return 0;

                std::vector<WOWGUID> targets;
                for (uint64_t guid : r.targets) {
                    if (FindUnit(guid)) targets.push_back(WOWGUID{ guid });
                }
                if (targets.empty() && !r.toPosition) return 0;

                uint32_t slot = m_nextBeam++ % kBeams;
                for (uint32_t i = 0; i < kBeams && m_beamLive[slot]; ++i) slot = m_nextBeam++ % kBeams;

                SpellVisualKitRec& kit = m_beamKits[slot];
                memset(&kit, 0, sizeof(kit));
                kit.m_id = kRecIdBase + static_cast<int32_t>(kRecs + slot);
                for (int i = 0; i < 4; ++i) kit.m_charProc[i] = -1;

                const C3Vector at(r.position[0], r.position[1], r.position[2]);
                WOWGUID self{ r.caster };
                CEffect* effect = new (SMemAlloc(sizeof(CEffect), __FILE__, __LINE__, 0)) CEffect();
                effect->AddLightning(0, r.spellId, &kit, &self, 0);
                SpellVisualsCreateChainLightning(caster, effect, r.chainId, !r.once, false, r.spellId, targets.data(), static_cast<uint32_t>(targets.size()),
                                                 effect->m_lightning, 12, r.toPosition ? &at : nullptr, caster->m_lightningSequence);
                effect->Release();

                if (r.once) return 0;
                m_beamLive[slot] = true;
                m_beams[++m_next] = { r.caster, slot };
                return m_next;
            }

            void PlayUnitSound(uint64_t guid, uint32_t soundType) override
            {
                CGUnit_C* unit = FindUnit(guid);
                if (unit && soundType < NUM_UNITSOUNDTYPES) unit->PlayUnitSound(static_cast<UNITSOUNDTYPE>(soundType), 0);
            }

            uint32_t StartScreen(uint64_t unit, uint32_t id, bool once) override
            {
                if (unit != ClntObjMgrGetActivePlayer().m_guid) return 0;      // only your own screen

                if (once) {
                    wxl::LogCat("SPELLFX", "screen effect %u needs a row with an end event: not applied", id);
                    return 0;
                }

                s_screen.push_back({ ++m_next, static_cast<int32_t>(id) });
                CGWorldFrame::SetScreenEffect(static_cast<int32_t>(id));
                return m_next;
            }

            uint32_t StartDecal(const DecalRequest& r) override
            {
                const uint32_t handle = decals::Add(r.unit, r.unit ? nullptr : r.position, r.look, r.once);
                return handle && !r.once ? (handle | kDecalHandle) : 0;
            }

            uint32_t StartLook(const LookRequest& r) override
            {
                const uint32_t handle = render::Add(r.unit, r.look, r.once);
                return handle && !r.once ? (handle | kLookHandle) : 0;
            }

            void PlayShake(const ShakeRequest& r) override
            {
                C3Vector at(r.position[0], r.position[1], r.position[2]);
                if (r.unit) {
                    CGObject_C* object = ClntObjMgrObjectPtr(WOWGUID{ r.unit }, TYPEMASK_OBJECT, __FILE__, __LINE__);
                    if (!object) return;
                    at = object->GetPosition();
                } else if (!r.hasPosition) {
                    return;
                }

                SpellVisualsPlayCameraShakeID(static_cast<int32_t>(r.shakeId), &at);
            }

            void Stop(uint32_t handle) override
            {
                if (handle & kLookHandle) {
                    render::Remove(handle & ~kLookHandle);
                    return;
                }

                if (handle & kDecalHandle) {
                    decals::Remove(handle & ~kDecalHandle);
                    return;
                }

                auto beam = m_beams.find(handle);
                if (beam != m_beams.end()) {
                    const uint32_t slot = beam->second.second;
                    if (CGUnit_C* unit = FindUnit(beam->second.first)) CEffect::WxlDestroyByKit(unit, &m_beamKits[slot]);
                    m_beamLive[slot] = false;
                    m_beams.erase(beam);
                    return;
                }

                for (auto s = s_screen.begin(); s != s_screen.end(); ++s) {
                    if (s->handle != handle) continue;
                    s_screen.erase(s);
                    CGWorldFrame::UpdateScreenEffect();
                    return;
                }

                for (auto a = s_held.begin(); a != s_held.end(); ++a) {
                    if (a->handle != handle) continue;
                    const uint64_t guid = a->unit;
                    s_held.erase(a);
                    if (CGUnit_C* unit = FindUnit(guid)) unit->UpdateBaseAnimation(0, -1);
                    return;
                }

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

                if (p.proc >= 0) {
                    CGUnit_C* unit = static_cast<CGUnit_C*>(ClntObjMgrObjectPtr(WOWGUID{ p.unit }, TYPEMASK_UNIT, __FILE__, __LINE__));
                    if (!unit) return;

                    if (p.proc == 1) {
                        unit->ReleaseEffectsBySpell(static_cast<int32_t>(p.spellId));
                    } else if (p.proc == 14) {
                        unit->ReleaseAurasBySpell(static_cast<int32_t>(p.spellId));
                        unit->ApplyModelFade();
                    } else {
                        CEffect::WxlDestroyByKit(unit, p.kit);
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
            uint32_t Now() override { return render::Now(); }

            bool Position(uint64_t guid, float (&out)[3]) override
            {
                CGObject_C* object = ClntObjMgrObjectPtr(WOWGUID{ guid }, TYPEMASK_OBJECT, __FILE__, __LINE__);
                if (!object) return false;
                const C3Vector at = object->GetPosition();
                out[0] = at.x;
                out[1] = at.y;
                out[2] = at.z;
                return true;
            }

            float SpellRadius(uint32_t spellId) override
            {
                SpellRec spell;
                memset(&spell, 0, sizeof(spell));
                if (!g_spellDB.GetRecord(static_cast<int32_t>(spellId), &spell)) return 0.0f;

                float largest = 0.0f;
                for (int i = 0; i < 3; ++i) {
                    if (!spell.m_effectRadiusIndex[i]) continue;
                    const SpellRadiusRec* radius = g_spellRadiusDB.GetRecord(spell.m_effectRadiusIndex[i]);
                    if (radius && radius->m_radius > largest) largest = radius->m_radius;
                }
                return largest;
            }

            void FireMissile(uint64_t casterGuid, uint32_t spellId, uint64_t target, const float* destination, const MissileRow& row,
                             const char* modelPath, float scale) override
            {
                CGUnit_C* caster = FindUnit(casterGuid);
                if (!caster || (!destination && !FindUnit(target))) return;

                C3Vector to(0.0f, 0.0f, 0.0f);
                if (destination) to = C3Vector(destination[0], destination[1], destination[2]);

                caster->WxlCreateSpellFxMissile(WOWGUID{ target }, destination ? &to : nullptr, WOWGUID{ 0 }, 0, static_cast<int32_t>(spellId), 1, 1, 0,
                                                modelPath, scale, row);
                caster->ReleaseMissiles();
            }

            bool Ask(Query query, uint64_t guid, long argument, long& answer) override
            {
                CGUnit_C* unit = FindUnit(guid);
                if (!unit || !unit->m_unit) return false;
                const uint64_t self = ClntObjMgrGetActivePlayer().m_guid;

                switch (query) {
                    case Query::AuraStacks:
                        answer = 0;
                        for (uint32_t i = 0; i < unit->GetAuraCount(); ++i) {
                            const AuraData* aura = unit->GetAura(i);
                            if (aura && aura->m_spellId == argument) {
                                const long stacks = aura->m_stackCount > 1 ? aura->m_stackCount : 1;
                                if (stacks > answer) answer = stacks;
                            }
                        }
                        return true;

                    case Query::HealthPct:
                        if (!unit->m_unit->m_unitFieldMaxhealth) return false;
                        answer = static_cast<long>(100.0 * unit->m_unit->m_unitFieldHealth / unit->m_unit->m_unitFieldMaxhealth);
                        return true;

                    case Query::Race:   answer = unit->m_unit->m_unitFieldBytes0[0]; return true;
                    case Query::Class:  answer = unit->m_unit->m_unitFieldBytes0[1]; return true;
                    case Query::Gender: answer = unit->m_unit->m_unitFieldBytes0[2]; return true;

                    case Query::Relation: {     // to you: 1 self, 2 party or raid, 4 friend, 8 enemy
                        CGUnit_C* player = FindUnit(self);
                        if (!player) return false;
                        const WOWGUID id{ guid };
                        if (guid == self) { answer = 1 | 4; return true; }
                        answer = (CGGameUI::IsPartyMember(id) || CGGameUI::IsRaidMemberOrPet(id)) ? 2 : 0;
                        const int reaction = static_cast<int>(player->UnitReaction(unit));
                        if (reaction >= static_cast<int>(UNIT_REACTION_FRIENDLY)) answer |= 4;
                        if (reaction <= static_cast<int>(UNIT_REACTION_UNFRIENDLY)) answer |= 8;
                        return true;
                    }

                    case Query::Item: {         // what a player is seen wearing
                        CGPlayer_C* player = static_cast<CGPlayer_C*>(ClntObjMgrObjectPtr(WOWGUID{ guid }, TYPEMASK_PLAYER, __FILE__, __LINE__));
                        if (!player) return false;
                        answer = 0;
                        for (int32_t slot = 0; slot < 19; ++slot) {
                            const VisibleItem_C* item = player->GetVisibleItem(slot);
                            if (item && item->m_itemId == argument) answer = 1;
                        }
                        return true;
                    }

                    case Query::Spell:          // the client only knows your own spells
                        if (guid != self) return false;
                        answer = unit->IsSpellKnown(static_cast<int32_t>(argument)) ? 1 : 0;
                        return true;

                    default:
                        return false;
                }
            }

        private:
            SpellVisualEffectNameRec m_recs[kRecs] = {};
            bool m_live[kRecs] = {};
            uint32_t m_nextRec = 0;
            uint32_t m_next = 0;
            std::unordered_map<uint32_t, Playing> m_playing;
            std::map<uint32_t, SpellVisualKitRec> m_procKits;
            SpellVisualKitRec m_beamKits[kBeams] = {};
            bool m_beamLive[kBeams] = {};
            uint32_t m_nextBeam = 0;
            std::map<uint32_t, std::pair<uint64_t, uint32_t>> m_beams;     // handle -> caster, kit slot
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

    void AttachRuntime(Hub& hub)
    {
        render::Init();
        hub.Subscribe(&OnHubEvent, nullptr);
    }

    bool SuppressStock(uint32_t spellId, uint64_t caster)
    {
        Dispatcher* d = Get();
        return d && d->Handles(spellId, caster) && wxl::ini::GetBool("SpellFx", "SuppressStock", true);
    }

    bool OwnsAnimations(uint32_t spellId, uint64_t caster)
    {
        Dispatcher* d = Get();
        return d && SuppressStock(spellId, caster) && d->Animates(spellId, caster);
    }

    void Decide(uint64_t caster, uint32_t spellId, uint64_t target)
    {
        if (Dispatcher* d = Get()) d->Decide(caster, spellId, target);
    }

    void Tick()
    {
        static uint32_t last = 0;
        Dispatcher* d = Get();
        if (!d) return;
        d->Advance();                     // offsets: every frame
        const uint32_t now = render::Now();
        if (now - last < 150) return;     // conditions: a few times a second
        last = now;
        d->Tick();
    }

    bool ScreenOverride(int32_t* screenEffectId)
    {
        if (s_screen.empty()) return false;
        *screenEffectId = s_screen.back().id;
        return true;
    }

    bool HeldAnimation(uint64_t unit, uint32_t* animationId)
    {
        for (size_t i = s_held.size(); i-- > 0;) {
            if (s_held[i].unit == unit) {
                *animationId = s_held[i].animationId;
                return true;
            }
        }

        return false;
    }

    const SpellVisualKitRec* StripKit(const SpellVisualKitRec* kit, bool dropAnimations)
    {
        // cached: effects may keep the pointer
        static std::unordered_map<int64_t, SpellVisualKitRec> stripped;
        if (!kit) return nullptr;

        const int64_t key = static_cast<int64_t>(kit->m_id) * 2 + (dropAnimations ? 1 : 0);
        auto it = stripped.find(key);
        if (it != stripped.end()) return &it->second;

        SpellVisualKitRec copy = *kit;
        copy.m_headEffect = copy.m_chestEffect = copy.m_baseEffect = 0;
        copy.m_leftHandEffect = copy.m_rightHandEffect = copy.m_breathEffect = 0;
        copy.m_leftWeaponEffect = copy.m_rightWeaponEffect = copy.m_worldEffect = 0;
        copy.m_specialEffect[0] = copy.m_specialEffect[1] = copy.m_specialEffect[2] = 0;
        if (dropAnimations) {
            copy.m_startAnimID = copy.m_animID = -1;
        }
        copy.m_soundID = 0;
        copy.m_shakeID = 0;
        for (int i = 0; i < 4; ++i) copy.m_charProc[i] = -1;    // 0 is a real procedure (chain effect)
        return &stripped.emplace(key, copy).first->second;
    }

    std::vector<LaunchMissile> MissilesFor(uint64_t caster, uint32_t spellId)
    {
        std::vector<LaunchMissile> out;
        Dispatcher* d = Get();
        if (!d || !d->Handles(spellId, caster)) return out;

        for (const MissileRow& row : d->Missiles(caster, spellId)) {
            if (const EffectName* name = d->FindEffectName(row.effectName)) out.push_back({ row, name->path.c_str(), name->scale });
        }

        return out;
    }

    void RuntimeDropUnit(uint64_t unit) { if (Dispatcher* d = Get()) d->DropUnit(unit); }
    void RuntimeReset()
    {
        if (Dispatcher* d = Get()) d->Reset();
        render::Clear();
        decals::Clear();
    }

    namespace render
    {
        const void* RootOf(const void* model)
        {
            const CM2Model* m = static_cast<const CM2Model*>(model);
            for (int hop = 0; m && m->m_attachParent && hop < 8; ++hop) m = m->m_attachParent;
            return m;
        }

        bool ModelLink(const void* model, const void** parent, uint32_t* attachId)
        {
            const CM2Model* m = static_cast<const CM2Model*>(model);
            if (!m || !m->m_attachParent) return false;
            *parent = m->m_attachParent;
            *attachId = m->m_attachmentId;
            return true;
        }

        bool UnitModel(uint64_t guid, const void** root, bool* mounted, float* zMin, float* zMax)
        {
            CGUnit_C* unit = FindUnit(guid);
            CM2Model* model = unit ? unit->GetObjectModel() : nullptr;
            if (!model || !model->IsLoaded(0, 0)) return false;

            const CAaBox box = model->GetBoundingBox();
            *zMin = box.b.z;
            *zMax = box.t.z;
            *root = RootOf(model);
            *mounted = unit->m_worldModel && unit->m_worldModel->m_attachParent;
            return true;
        }
    }
}
