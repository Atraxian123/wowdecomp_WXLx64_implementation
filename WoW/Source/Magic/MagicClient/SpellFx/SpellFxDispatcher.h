// Spell FX: turns hook events into effects, using the sidecar tables. No engine headers: the client is behind `Backend`.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxData.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"

#include <cmath>
#include <utility>

namespace spellfx
{
    struct ModelRequest
    {
        uint32_t spellId = 0;
        uint64_t unit = 0;                 // 0 = at `position`
        float position[3] = { 0, 0, 0 };
        const char* path = "";             // stays valid while the dispatcher lives
        float scale = 1.0f;
        int attachment = 19;
        bool once = false;                 // play through and remove itself
    };

    struct SoundRequest
    {
        uint32_t spellId = 0;
        uint64_t unit = 0;
        bool hasPosition = false;
        float position[3] = { 0, 0, 0 };
        uint32_t soundId = 0;
        bool once = false;
    };

    struct ProcedureRequest
    {
        uint32_t spellId = 0;
        uint64_t unit = 0;
        Procedure procedure;
        bool once = false;
    };

    struct AnimationRequest
    {
        uint32_t spellId = 0;
        uint64_t unit = 0;
        uint32_t animationId = 0;          // AnimationData.dbc
        bool once = false;
    };

    struct ShakeRequest
    {
        uint64_t unit = 0;                 // 0 = at `position`
        bool hasPosition = false;
        float position[3] = { 0, 0, 0 };
        uint32_t shakeId = 0;              // SpellEffectCameraShakes.dbc
    };

    struct LookRequest
    {
        uint64_t unit = 0;
        Look look;
        bool once = false;
    };

    struct BeamRequest
    {
        uint32_t spellId = 0;
        uint64_t caster = 0;
        std::vector<uint64_t> targets;     // the beam runs through them in order
        bool toPosition = false;
        float position[3] = { 0, 0, 0 };
        uint32_t chainId = 0;              // SpellChainEffects.dbc
        bool once = false;
    };

    struct DecalRequest
    {
        uint64_t unit = 0;                 // 0 = stays at `position`
        float position[3] = { 0, 0, 0 };
        Look look;
        bool once = false;
    };

    class Backend
    {
    public:
        virtual ~Backend() = default;
        virtual uint32_t StartModel(const ModelRequest& request) = 0;   // 0 = nothing to stop later
        virtual uint32_t StartSound(const SoundRequest& request) = 0;
        virtual uint32_t StartProcedure(const ProcedureRequest& request) = 0;
        virtual uint32_t StartAnimation(const AnimationRequest& request) = 0;
        virtual uint32_t StartBeam(const BeamRequest& request) = 0;
        virtual void PlayUnitSound(uint64_t unit, uint32_t soundType) = 0;
        virtual uint32_t StartScreen(uint64_t unit, uint32_t screenEffectId, bool once) = 0;
        virtual uint32_t StartDecal(const DecalRequest& request) = 0;
        virtual uint32_t StartLook(const LookRequest& request) = 0;
        virtual void PlayShake(const ShakeRequest& request) = 0;   // ends by itself
        virtual void Stop(uint32_t handle) = 0;
        virtual uint32_t Random() = 0;
        virtual uint32_t Now() = 0;        // milliseconds
        virtual bool Position(uint64_t unit, float (&out)[3]) = 0;
        virtual float SpellRadius(uint32_t spellId) = 0;      // yards; 0 = the spell has none
        // one cosmetic missile; `destination` null = it homes on `target`
        virtual void FireMissile(uint64_t caster, uint32_t spellId, uint64_t target, const float* destination, const MissileRow& row,
                                 const char* modelPath, float scale) = 0;
        /// A fact about a unit for the conditions; false = this client cannot know it.
        virtual bool Ask(Query query, uint64_t unit, long argument, long& answer) = 0;
    };

    class Dispatcher
    {
    public:
        Dispatcher(Data data, Backend& backend) : m_data(std::move(data)), m_backend(backend) {}

        // The spell is listed and, for this caster, some row's conditions hold: it is ours to draw.
        bool Handles(uint32_t spellId, uint64_t caster = 0)
        {
            if (!m_data.spells.count(spellId)) return false;
            auto it = m_choice.find({ caster, spellId });
            return it != m_choice.end() ? it->second != 0 : !Eligible(spellId, caster, 0).empty();
        }

        // Called before the client draws the precast: the visual is chosen here, with the cast's target.
        void Decide(uint64_t caster, uint32_t spellId, uint64_t target)
        {
            if (!m_data.spells.count(spellId)) return;
            const CastKey key{ caster, spellId };
            Choose(key, target);
            m_pending[key] = true;
        }

        // Conditions can change while an effect lasts (stacks, health): swap those whose visual is no longer right.
        void Tick()
        {
            for (auto& kv : m_lasting)
            {
                Lasting& l = kv.second;
                const uint32_t visual = Keep(l.visual, l.context.spellId, l.context.caster, l.context.target);
                if (visual == l.visual) continue;
                for (size_t i = m_active.size(); i-- > 0;)
                    if (m_active[i].instance == l.context.instance && m_active[i].start == static_cast<uint32_t>(l.event)) Remove(i);
                for (size_t i = m_waiting.size(); i-- > 0;)
                    if (m_waiting[i].context.instance == l.context.instance && m_waiting[i].event == l.event) m_waiting.erase(m_waiting.begin() + i);
                l.visual = visual;
                m_choice[{ l.context.caster, l.context.spellId }] = visual;
                Run(visual, l.event, l.context);
            }
        }

        // Some row of the chosen visual plays an animation: the stock animations then give way.
        bool Animates(uint32_t spellId, uint64_t caster = 0)
        {
            std::vector<uint32_t> visuals;
            auto chosen = m_choice.find({ caster, spellId });
            if (chosen != m_choice.end()) visuals.push_back(chosen->second);
            else for (const SpellRow* r : Eligible(spellId, caster, 0)) visuals.push_back(r->visual);

            for (uint32_t visual : visuals)
            {
                auto rows = m_data.events.find(visual);
                if (rows == m_data.events.end()) continue;
                for (const EventRow& row : rows->second)
                {
                    auto kit = m_data.kits.find(row.kit);
                    if (kit == m_data.kits.end()) continue;
                    for (const KitEffect& e : kit->second)
                        if (e.type == 6) return true;
                }
            }
            return false;
        }

        // The missiles of the visual chosen for this caster's cast.
        std::vector<MissileRow> Missiles(uint64_t caster, uint32_t spellId)
        {
            const uint32_t visual = Chosen(caster, spellId);
            auto set = m_data.visualSet.find(visual);
            if (set == m_data.visualSet.end()) return {};
            auto rows = m_data.missiles.find(set->second);
            return rows == m_data.missiles.end() ? std::vector<MissileRow>() : rows->second;
        }

        const EffectName* FindEffectName(uint32_t id) const
        {
            auto it = m_data.effectNames.find(id);
            return it == m_data.effectNames.end() ? nullptr : &it->second;
        }

        void OnEvent(Event event, const Context& c)
        {
            StopFor(event, c);
            const uint32_t number = static_cast<uint32_t>(event);
            if (number == 8 || number == 10 || number == 12 || number == 17) m_lasting.erase(c.instance);
            if (!m_data.spells.count(c.spellId)) return;
            const CastKey key{ c.caster, c.spellId };
            const uint64_t target = (event == Event::Cast && c.hitCount) ? c.hits[0] : c.target;
            const bool lasting = number == 7 || number == 9 || number == 11 || number == 16;

            // one choice per cast: taken before the precast, or at the cast when there was no precast
            if (event == Event::PrecastStart) { if (!m_pending[key]) Choose(key, target); m_pending[key] = true; }
            else if (event == Event::PrecastEnd && c.reason != EndReason::Finished) m_pending[key] = false;
            else if (event == Event::Cast) { if (!m_pending[key]) Choose(key, target); m_pending[key] = false; }
            else if (lasting)      // a lasting effect keeps the cast's choice while it still holds
            {
                auto it = m_choice.find(key);
                m_choice[key] = Keep(it == m_choice.end() ? 0 : it->second, c.spellId, c.caster, c.target);
            }

            const uint32_t visual = Chosen(c.caster, c.spellId);
            if (lasting)
            {
                Lasting l{ event, c, visual };
                l.context.hits = l.context.misses = nullptr;
                l.context.hitCount = l.context.missCount = 0;
                m_lasting[c.instance] = l;
            }
            Run(visual, event, c);
        }

        // Every frame: starts and stops whatever an offset has held back.
        void Advance()
        {
            const uint32_t now = m_backend.Now();
            for (size_t i = m_active.size(); i-- > 0;)
                if (m_active[i].stopping && Due(now, m_active[i].stopAt)) Remove(i);

            std::vector<Waiting> due;
            for (size_t i = 0; i < m_waiting.size();)
                if (Due(now, m_waiting[i].startAt)) { due.push_back(m_waiting[i]); m_waiting.erase(m_waiting.begin() + i); }
                else ++i;
            for (const Waiting& w : due) Launch(w);

            for (size_t i = 0; i < m_repeaters.size();)
            {
                Repeater& r = m_repeaters[i];
                if (!r.held && (r.barrage ? r.left <= 0 : Due(now, r.until))) { m_repeaters.erase(m_repeaters.begin() + i); continue; }
                if (Due(now, r.next))
                {
                    r.next = now + static_cast<uint32_t>(r.interval);      // no catching up after a stall
                    Repeat(r, now);
                }
                ++i;
            }
        }

        size_t WaitingCount() const { return m_waiting.size(); }
        size_t RepeaterCount() const { return m_repeaters.size(); }

        void DropUnit(uint64_t unit)
        {
            for (size_t i = m_waiting.size(); i-- > 0;)
            {
                const Waiting& w = m_waiting[i];
                bool involved = w.context.caster == unit || w.context.target == unit;
                for (uint64_t u : w.units) involved = involved || u == unit;
                if (involved) m_waiting.erase(m_waiting.begin() + i);
            }
            for (size_t i = m_repeaters.size(); i-- > 0;)
                if (m_repeaters[i].unit == unit || m_repeaters[i].caster == unit) m_repeaters.erase(m_repeaters.begin() + i);
            for (size_t i = m_active.size(); i-- > 0;)
                if (m_active[i].unit == unit) Remove(i);
            for (auto it = m_lasting.begin(); it != m_lasting.end();)
                if (it->second.context.caster == unit || it->second.context.target == unit) it = m_lasting.erase(it); else ++it;
        }

        void Reset()
        {
            while (!m_active.empty()) Remove(m_active.size() - 1);
            m_choice.clear(); m_pending.clear(); m_turn.clear(); m_lasting.clear(); m_waiting.clear(); m_repeaters.clear();
        }

        size_t ActiveCount() const { return m_active.size(); }

    private:
        using CastKey = std::pair<uint64_t, uint32_t>;
        struct Active
        {
            uint32_t start, end; uint64_t instance, caster, unit; uint32_t spellId, handle;
            uint32_t endOffset = 0, stopAt = 0; bool stopping = false;
        };
        static constexpr uint32_t kRepeater = 0x20000000u;    // handles of our own timers, below the backend's flags
        static constexpr size_t kRepeaters = 32;

        struct Repeater      // an emission or a barrage
        {
            uint32_t handle = 0; bool barrage = false, held = false;
            uint32_t spellId = 0; uint64_t caster = 0, unit = 0;       // unit 0 = at `position`
            float position[3] = { 0, 0, 0 };
            Emission emission; Barrage shot;
            int interval = 250, left = 0; uint32_t start = 0, next = 0, until = 0;
        };
        struct Waiting       // a row that has met its event and waits for its offset
        {
            EventRow row; Event event; Context context; std::vector<uint64_t> units; bool atPlace = false;
            uint32_t startAt = 0, stopAt = 0; bool stopping = false;
        };

        struct Lasting { Event event; Context context; uint32_t visual; };

        static bool Compare(long a, const std::string& how, long b)
        {
            if (how == "=" || how == "==") return a == b;
            if (how == ">") return a > b;
            if (how == "<") return a < b;
            if (how == "<=") return a <= b;
            return a >= b;
        }

        // One line. A fact that cannot be known fails, negated or not: the default visual is then used.
        bool Passes(const Condition& r, uint64_t caster, uint64_t target)
        {
            const uint64_t unit = r.onTarget ? target : caster;
            long answer = 0;
            const long argument = (r.query == Query::AuraStacks || r.query == Query::Item || r.query == Query::Spell) ? r.value1 : 0;
            if (r.query == Query::Unknown || !unit || !m_backend.Ask(r.query, unit, argument, answer)) return false;

            bool yes = false;
            switch (r.query)
            {
                case Query::AuraStacks: yes = Compare(answer, r.compare, r.value2); break;
                case Query::HealthPct:  yes = Compare(answer, r.compare, r.value1); break;
                case Query::Class:
                case Query::Race:       yes = answer > 0 && (r.value1 & (1L << (answer - 1))) != 0; break;     // a mask, as AzerothCore's
                case Query::Gender:     yes = answer == r.value1; break;
                case Query::Relation:   yes = (answer & r.value1) != 0; break;
                default:                yes = answer != 0; break;
            }
            return yes != r.negate;
        }

        bool Holds(uint32_t id, uint64_t caster, uint64_t target)
        {
            if (!id) return true;
            auto it = m_data.conditions.find(id);
            if (it == m_data.conditions.end()) return false;
            std::map<uint32_t, bool> groups;
            for (const Condition& r : it->second)
            {
                auto g = groups.insert({ r.group, true }).first;
                if (g->second) g->second = Passes(r, caster, target);
            }
            for (const auto& g : groups) if (g.second) return true;
            return false;
        }

        // the met rows of the highest priority
        std::vector<const SpellRow*> Eligible(uint32_t spellId, uint64_t caster, uint64_t target)
        {
            std::vector<const SpellRow*> out;
            auto it = m_data.spells.find(spellId);
            if (it == m_data.spells.end()) return out;
            for (const SpellRow& r : it->second)
            {
                if (!out.empty() && r.priority < out[0]->priority) continue;
                if (!Holds(r.condition[0], caster, target) || !Holds(r.condition[1], caster, target) || !Holds(r.condition[2], caster, target)) continue;
                if (!out.empty() && r.priority > out[0]->priority) out.clear();
                out.push_back(&r);
            }
            return out;
        }

        // `current` while it is still among the best rows, else a new pick (0 = none: stock)
        uint32_t Keep(uint32_t current, uint32_t spellId, uint64_t caster, uint64_t target)
        {
            const auto rows = Eligible(spellId, caster, target);
            for (const SpellRow* r : rows) if (r->visual == current) return current;
            return rows.empty() ? 0 : Pick({ caster, spellId }, rows);
        }

        void Run(uint32_t visual, Event event, const Context& c)
        {
            auto rows = m_data.events.find(visual);
            if (rows == m_data.events.end()) return;
            for (const EventRow& row : rows->second)
            {
                if (row.start != static_cast<uint32_t>(event)) continue;
                const bool fromMissile = event == Event::TravelStart || event == Event::TravelEnd || event == Event::Impact;
                if (fromMissile && row.missileSlot >= 0 && row.missileSlot != c.missileSlot) continue;
                Start(row, event, c);
            }
        }

        void Choose(const CastKey& key, uint64_t target)
        {
            const auto rows = Eligible(key.second, key.first, target);
            m_choice[key] = rows.empty() ? 0 : Pick(key, rows);
        }

        uint32_t Pick(const CastKey& key, const std::vector<const SpellRow*>& rows)
        {
            const SpellRow* pick = rows[0];
            if (rows.size() > 1 && pick->pickMode == "alternate")
                pick = rows[m_turn[key]++ % rows.size()];
            else if (rows.size() > 1)
            {
                uint32_t total = 0;
                for (const SpellRow* r : rows) total += r->weight > 0 ? r->weight : 0;
                if (total)
                {
                    uint32_t at = m_backend.Random() % total;
                    for (const SpellRow* r : rows)
                    {
                        const uint32_t w = r->weight > 0 ? r->weight : 0;
                        if (at < w) { pick = r; break; }
                        at -= w;
                    }
                }
            }
            return pick->visual;
        }

        uint32_t Chosen(uint64_t caster, uint32_t spellId)
        {
            const CastKey key{ caster, spellId };
            if (!m_choice.count(key)) Choose(key, 0);
            auto it = m_choice.find(key);
            return it == m_choice.end() ? 0 : it->second;
        }

        std::vector<uint64_t> Units(uint32_t target, Event event, const Context& c) const
        {
            std::vector<uint64_t> units;
            if (target == 1) units.push_back(c.caster);
            else if (target == 2 || target == 4)
            {
                if (event == Event::Cast && c.hitCount) units.assign(c.hits, c.hits + c.hitCount);
                else units.push_back(c.target);
            }
            std::vector<uint64_t> out;
            for (uint64_t u : units)
                if (u && (target != 4 || u != c.caster)) out.push_back(u);
            return out;
        }

        // The units are taken when the event arrives (the Context's lists do not outlive it).
        void Start(const EventRow& row, Event event, const Context& c)
        {
            Waiting w;
            w.row = row; w.event = event; w.context = c;
            w.context.hits = w.context.misses = nullptr;
            w.context.hitCount = w.context.missCount = 0;
            w.units = Units(row.target, event, c);
            w.atPlace = row.target == 3 && c.hasPosition;
            if (w.atPlace) w.units.assign(1, 0);

            if (!row.startOffset) { Launch(w); return; }
            w.startAt = m_backend.Now() + static_cast<uint32_t>(row.startOffset);
            m_waiting.push_back(w);
        }

        void Launch(const Waiting& w)
        {
            const EventRow& row = w.row;
            const Context& c = w.context;
            const std::vector<uint64_t>& units = w.units;
            const bool atPlace = w.atPlace;
            auto kit = m_data.kits.find(row.kit);
            if (kit == m_data.kits.end()) return;
            // ends that never stop anything: none, one shot, and the AreaHit end that arrives at once
            const bool once = row.end == 0 || row.end == 13 || row.end == 15;
            auto hold = [&](uint64_t unit, uint32_t handle) {
                Active a{ row.start, row.end, c.instance, c.caster, unit, c.spellId, handle };
                a.endOffset = static_cast<uint32_t>(row.endOffset);
                a.stopAt = w.stopAt; a.stopping = w.stopping;      // its end came while it was still waiting
                m_active.push_back(a);
            };

            // a beam is one effect from the caster through all the row's targets
            for (const KitEffect& e : kit->second)
            {
                if (e.type != 13 || !c.caster) continue;
                BeamRequest b;
                b.spellId = c.spellId; b.caster = c.caster; b.chainId = e.ref; b.once = once; b.toPosition = atPlace;
                for (uint64_t u : units) if (u && u != c.caster) b.targets.push_back(u);
                for (int i = 0; i < 3; ++i) b.position[i] = c.position[i];
                if (!atPlace && b.targets.empty()) continue;
                const uint32_t handle = m_backend.StartBeam(b);
                if (handle && !once) hold(c.caster, handle);
            }

            for (uint64_t unit : units)
                for (const KitEffect& e : kit->second)
                {
                    uint32_t handle = 0;
                    if (e.type == 8)
                    {
                        auto found = m_data.emissions.find(e.ref);
                        if (found == m_data.emissions.end()) continue;
                        Repeater r;
                        r.held = !once; r.spellId = c.spellId; r.caster = c.caster; r.unit = unit; r.emission = found->second;
                        r.interval = r.emission.interval; r.until = m_backend.Now() + static_cast<uint32_t>(r.emission.duration);
                        for (int i = 0; i < 3; ++i) r.position[i] = c.position[i];
                        handle = AddRepeater(r);
                    }
                    else if (e.type == 17)
                    {
                        // its own missiles raise events 4 to 6: a barrage row there would feed itself
                        auto found = m_data.barrages.find(e.ref);
                        if (found == m_data.barrages.end() || !c.caster || (row.start >= 4 && row.start <= 6)) continue;
                        Repeater r;
                        r.barrage = true; r.held = !once; r.spellId = c.spellId; r.caster = c.caster; r.unit = unit; r.shot = found->second;
                        r.interval = r.shot.interval; r.left = r.shot.count;
                        for (int i = 0; i < 3; ++i) r.position[i] = c.position[i];
                        handle = AddRepeater(r);
                    }
                    else if (e.type == 10)
                    {
                        if (unit) m_backend.PlayUnitSound(unit, e.ref);
                    }
                    else if (e.type == 19)
                    {
                        if (unit) handle = m_backend.StartScreen(unit, e.ref, once);
                    }
                    else if (e.type == 20)
                    {
                        auto found = m_data.looks.find({ e.type, e.ref });
                        if (found == m_data.looks.end()) continue;
                        DecalRequest q;
                        q.unit = unit; q.look = found->second; q.once = once;
                        for (int i = 0; i < 3; ++i) q.position[i] = c.position[i];
                        handle = m_backend.StartDecal(q);
                    }
                    else if (e.type == 1)
                    {
                        auto found = m_data.procedures.find(e.ref);
                        if (found == m_data.procedures.end() || !unit) continue;    // procedures act on a unit
                        ProcedureRequest p;
                        p.spellId = c.spellId; p.unit = unit; p.procedure = found->second; p.once = once;
                        handle = m_backend.StartProcedure(p);
                    }
                    else if (e.type == 3)
                    {
                        ShakeRequest q;
                        q.unit = unit; q.shakeId = e.ref; q.hasPosition = c.hasPosition;
                        for (int i = 0; i < 3; ++i) q.position[i] = c.position[i];
                        m_backend.PlayShake(q);
                    }
                    else if (e.type == 6)
                    {
                        if (!unit) continue;
                        AnimationRequest a;
                        a.spellId = c.spellId; a.unit = unit; a.animationId = e.ref; a.once = once;
                        handle = m_backend.StartAnimation(a);
                    }
                    else if (e.type == 7 || e.type == 9 || e.type == 11 || e.type == 12 || e.type == 16 || e.type == 101)
                    {
                        auto found = m_data.looks.find({ e.type, e.ref });
                        if (found == m_data.looks.end() || !unit) continue;    // looks are drawn on units
                        LookRequest l;
                        l.unit = unit; l.look = found->second; l.once = once;
                        handle = m_backend.StartLook(l);
                    }
                    else if (e.type == 2)
                    {
                        const EffectName* name = FindEffectName(e.ref);
                        if (!name) continue;
                        ModelRequest m;
                        m.spellId = c.spellId; m.unit = unit; m.path = name->path.c_str(); m.scale = name->scale * e.scale;
                        m.attachment = e.attachment; m.once = once;
                        for (int i = 0; i < 3; ++i) m.position[i] = c.position[i];
                        handle = m_backend.StartModel(m);
                    }
                    else if (e.type == 5)
                    {
                        SoundRequest s;
                        s.spellId = c.spellId; s.unit = unit; s.soundId = e.ref; s.once = once;
                        s.hasPosition = c.hasPosition;
                        for (int i = 0; i < 3; ++i) s.position[i] = c.position[i];
                        handle = m_backend.StartSound(s);
                    }
                    if (handle && !once) hold(unit, handle);
                }
        }

        static bool Due(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }

        // Is this the event that ends an effect started by `start`, for this instance or this unit?
        static bool Ends(uint32_t e, const Context& c, uint32_t start, uint32_t end, uint64_t instance, uint64_t caster, uint64_t unit,
                         uint32_t spellId)
        {
            if (end != e) return false;
            const bool paired = e == start + 1 && (start == 1 || start == 4 || start == 7 || start == 9 || start == 11 || start == 16);
            if (paired) return instance == c.instance;      // the End of the very instance that started it
            const bool holder = e != 8 && e != 17 ? true : (unit == c.target || unit == c.caster);
            return caster == c.caster && spellId == c.spellId && holder;
        }

        void StopFor(Event event, const Context& c)
        {
            const uint32_t e = static_cast<uint32_t>(event);
            const uint32_t now = m_backend.Now();

            for (size_t i = m_active.size(); i-- > 0;)
            {
                Active& a = m_active[i];
                if (a.stopping || !Ends(e, c, a.start, a.end, a.instance, a.caster, a.unit, a.spellId)) continue;
                if (!a.endOffset) Remove(i);
                else { a.stopping = true; a.stopAt = now + a.endOffset; }
            }

            const bool phaseEnd = e == 2 || e == 5 || e == 8 || e == 10 || e == 12 || e == 17;
            for (size_t i = m_waiting.size(); i-- > 0;)
            {
                Waiting& w = m_waiting[i];
                const uint32_t start = static_cast<uint32_t>(w.event);
                const bool once = w.row.end == 0 || w.row.end == 13 || w.row.end == 15;
                if (once)
                {   // its moment is over before it could play
                    if (phaseEnd && e == start + 1 && w.context.instance == c.instance) m_waiting.erase(m_waiting.begin() + i);
                    continue;
                }
                const uint64_t unit = w.units.empty() ? 0 : w.units[0];     // as for a running effect
                if (w.stopping || !Ends(e, c, start, w.row.end, w.context.instance, w.context.caster, unit, w.context.spellId))
                    continue;
                w.stopping = true;
                w.stopAt = now + static_cast<uint32_t>(w.row.endOffset);
                if (Due(w.startAt, w.stopAt)) m_waiting.erase(m_waiting.begin() + i);     // it would stop before it started
            }
        }

        void Remove(size_t i)
        {
            const uint32_t handle = m_active[i].handle;
            m_active.erase(m_active.begin() + i);
            if ((handle & 0xE0000000u) != kRepeater) { m_backend.Stop(handle); return; }
            for (size_t r = m_repeaters.size(); r-- > 0;)
                if (m_repeaters[r].handle == handle) m_repeaters.erase(m_repeaters.begin() + r);
        }

        float Chance() { return static_cast<float>(m_backend.Random() % 10000) / 10000.0f; }

        // a point within `radius` of `at`, spread evenly over the disc (or on its edge)
        void Scatter(const float (&at)[3], float radius, bool edge, float (&out)[3])
        {
            const float angle = Chance() * 6.2831853f, r = edge ? radius : radius * std::sqrt(Chance());
            out[0] = at[0] + r * std::cos(angle);
            out[1] = at[1] + r * std::sin(angle);
            out[2] = at[2];
        }

        uint32_t AddRepeater(Repeater r)
        {
            if (m_repeaters.size() >= kRepeaters) return 0;
            r.handle = kRepeater | (++m_nextRepeater & 0x0FFFFFFFu);
            r.start = m_backend.Now();
            r.next = r.start;            // the first one on the next frame
            m_repeaters.push_back(r);
            return r.handle;
        }

        void Repeat(Repeater& r, uint32_t now)
        {
            float centre[3] = { r.position[0], r.position[1], r.position[2] };
            if (r.unit && !m_backend.Position(r.unit, centre)) return;

            if (r.barrage)
            {
                const EffectName* name = FindEffectName(r.shot.effectName);
                if (!name || (!r.held && r.left-- <= 0)) return;
                MissileRow row;
                row.slot = r.shot.slot; row.effectName = r.shot.effectName; row.motion = r.shot.motion; row.sound = r.shot.sound;
                row.speed = r.shot.speed; row.launchAttachment = r.shot.launch; row.impactAttachment = r.shot.impact;
                if (r.unit && r.shot.spread <= 0.0f) m_backend.FireMissile(r.caster, r.spellId, r.unit, nullptr, row, name->path.c_str(), name->scale);
                else
                {
                    float to[3];
                    Scatter(centre, r.shot.spread, false, to);
                    m_backend.FireMissile(r.caster, r.spellId, 0, to, row, name->path.c_str(), name->scale);
                }
                return;
            }

            const Emission& e = r.emission;
            const EffectName* name = FindEffectName(e.effectName);
            if (!name) return;
            float radius = e.radius > 0.0f ? e.radius : m_backend.SpellRadius(r.spellId);
            if (radius <= 0.0f) radius = 5.0f;
            if (e.pattern == "wave")      // a ring that grows from the centre over the duration, then starts again
            {
                const uint32_t length = e.duration > 0 ? static_cast<uint32_t>(e.duration) : 1000u;
                radius *= static_cast<float>((now - r.start) % length + 1) / static_cast<float>(length);
            }
            const float turn = Chance() * 6.2831853f;
            for (int i = 0; i < e.count; ++i)
            {
                float at[3];
                if (e.pattern == "ring" || e.pattern == "wave")
                {   // evenly round the circle
                    const float angle = turn + 6.2831853f * static_cast<float>(i) / static_cast<float>(e.count);
                    at[0] = centre[0] + radius * std::cos(angle); at[1] = centre[1] + radius * std::sin(angle); at[2] = centre[2];
                }
                else Scatter(centre, radius, false, at);

                ModelRequest m;
                m.spellId = r.spellId; m.path = name->path.c_str(); m.scale = name->scale * e.scale; m.once = true;
                for (int k = 0; k < 3; ++k) m.position[k] = at[k];
                m_backend.StartModel(m);
                if (e.sound && i == 0)
                {
                    SoundRequest s;
                    s.spellId = r.spellId; s.soundId = e.sound; s.once = true; s.hasPosition = true;
                    for (int k = 0; k < 3; ++k) s.position[k] = at[k];
                    m_backend.StartSound(s);
                }
            }
        }

        Data m_data;
        Backend& m_backend;
        std::vector<Active> m_active;
        std::map<CastKey, uint32_t> m_choice;
        std::map<CastKey, bool> m_pending;
        std::map<CastKey, uint32_t> m_turn;
        std::map<uint64_t, Lasting> m_lasting;      // by hub instance
        std::vector<Waiting> m_waiting;             // oldest first
        std::vector<Repeater> m_repeaters;
        uint32_t m_nextRepeater = 0;
    };
}
