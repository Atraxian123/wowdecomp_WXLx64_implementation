// Spell FX: turns hook events into effects, using the sidecar tables. No engine headers: the client is behind `Backend`.
#pragma once

#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxData.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"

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

    class Backend
    {
    public:
        virtual ~Backend() = default;
        virtual uint32_t StartModel(const ModelRequest& request) = 0;   // 0 = nothing to stop later
        virtual uint32_t StartSound(const SoundRequest& request) = 0;
        virtual uint32_t StartProcedure(const ProcedureRequest& request) = 0;
        virtual uint32_t StartAnimation(const AnimationRequest& request) = 0;
        virtual uint32_t StartLook(const LookRequest& request) = 0;
        virtual void PlayShake(const ShakeRequest& request) = 0;   // ends by itself
        virtual void Stop(uint32_t handle) = 0;
        virtual uint32_t Random() = 0;
    };

    class Dispatcher
    {
    public:
        Dispatcher(Data data, Backend& backend) : m_data(std::move(data)), m_backend(backend) {}

        // The spell has at least one row whose conditions hold: it is ours to draw.
        bool Handles(uint32_t spellId) const { return !Eligible(spellId).empty(); }

        // Some row of the spell's visuals plays an animation: the stock animations then give way.
        bool Animates(uint32_t spellId) const
        {
            for (const SpellRow* spell : Eligible(spellId))
            {
                auto rows = m_data.events.find(spell->visual);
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
            if (!Handles(c.spellId)) return;
            const CastKey key{ c.caster, c.spellId };

            // one choice per cast: taken at the precast, or at the cast when there was no precast
            if (event == Event::PrecastStart) { Choose(key); m_pending[key] = true; }
            else if (event == Event::PrecastEnd && c.reason != EndReason::Finished) m_pending[key] = false;
            else if (event == Event::Cast) { if (!m_pending[key]) Choose(key); m_pending[key] = false; }

            auto rows = m_data.events.find(Chosen(c.caster, c.spellId));
            if (rows == m_data.events.end()) return;
            for (const EventRow& row : rows->second)
            {
                if (row.start != static_cast<uint32_t>(event)) continue;
                const bool fromMissile = event == Event::TravelStart || event == Event::TravelEnd || event == Event::Impact;
                if (fromMissile && row.missileSlot >= 0 && row.missileSlot != c.missileSlot) continue;
                Start(row, event, c);
            }
        }

        void DropUnit(uint64_t unit)
        {
            for (size_t i = m_active.size(); i-- > 0;)
                if (m_active[i].unit == unit) Remove(i);
        }

        void Reset()
        {
            while (!m_active.empty()) Remove(m_active.size() - 1);
            m_choice.clear(); m_pending.clear(); m_turn.clear();
        }

        size_t ActiveCount() const { return m_active.size(); }

    private:
        using CastKey = std::pair<uint64_t, uint32_t>;
        struct Active { uint32_t start, end; uint64_t instance, caster, unit; uint32_t spellId, handle; };

        // Conditions are placeholders: a row that names any condition is never met yet.
        static bool Met(const SpellRow& r) { return !r.condition[0] && !r.condition[1] && !r.condition[2]; }

        // the met rows of the highest priority
        std::vector<const SpellRow*> Eligible(uint32_t spellId) const
        {
            std::vector<const SpellRow*> out;
            auto it = m_data.spells.find(spellId);
            if (it == m_data.spells.end()) return out;
            for (const SpellRow& r : it->second)
            {
                if (!Met(r) || (!out.empty() && r.priority < out[0]->priority)) continue;
                if (!out.empty() && r.priority > out[0]->priority) out.clear();
                out.push_back(&r);
            }
            return out;
        }

        void Choose(const CastKey& key)
        {
            const auto rows = Eligible(key.second);
            if (rows.empty()) return;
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
            m_choice[key] = pick->visual;
        }

        uint32_t Chosen(uint64_t caster, uint32_t spellId)
        {
            const CastKey key{ caster, spellId };
            if (!m_choice.count(key)) Choose(key);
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

        void Start(const EventRow& row, Event event, const Context& c)
        {
            auto kit = m_data.kits.find(row.kit);
            if (kit == m_data.kits.end()) return;
            // ends that never stop anything: none, one shot, and the AreaHit end that arrives at once
            const bool once = row.end == 0 || row.end == 13 || row.end == 15;

            std::vector<uint64_t> units = Units(row.target, event, c);
            const bool atPlace = row.target == 3 && c.hasPosition;
            if (atPlace) units.assign(1, 0);

            for (uint64_t unit : units)
                for (const KitEffect& e : kit->second)
                {
                    uint32_t handle = 0;
                    if (e.type == 1)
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
                    else if (e.type == 7 || e.type == 11 || e.type == 12 || e.type == 16 || e.type == 101)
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
                    if (handle && !once) m_active.push_back({ row.start, row.end, c.instance, c.caster, unit, c.spellId, handle });
                }
        }

        void StopFor(Event event, const Context& c)
        {
            const uint32_t e = static_cast<uint32_t>(event);
            for (size_t i = m_active.size(); i-- > 0;)
            {
                const Active& a = m_active[i];
                if (a.end != e) continue;
                const bool paired = e == a.start + 1 && (a.start == 1 || a.start == 4 || a.start == 7 || a.start == 9 || a.start == 11 || a.start == 16);   // the End of the very instance that started it
                const bool holder = e != 8 && e != 17 ? true : (a.unit == c.target || a.unit == a.caster);
                if (paired ? a.instance == c.instance : (a.caster == c.caster && a.spellId == c.spellId && holder)) Remove(i);
            }
        }

        void Remove(size_t i)
        {
            const uint32_t handle = m_active[i].handle;
            m_active.erase(m_active.begin() + i);
            m_backend.Stop(handle);
        }

        Data m_data;
        Backend& m_backend;
        std::vector<Active> m_active;
        std::map<CastKey, uint32_t> m_choice;
        std::map<CastKey, bool> m_pending;
        std::map<CastKey, uint32_t> m_turn;
    };
}
