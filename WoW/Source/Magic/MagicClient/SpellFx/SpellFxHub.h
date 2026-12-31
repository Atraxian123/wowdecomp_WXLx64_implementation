// Spell FX hooks: the event hub. No engine headers, so it is tested on its own (Tools/WxlModuleTest/spellfx_hub_test.cpp).
// Every Start it sends is followed by exactly one End with the same instance id. See README.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace spellfx
{
    // The numbers are retail's SpellVisualEvent StartEvent / EndEvent values.
    enum class Event : uint32_t
    {
        PrecastStart = 1, PrecastEnd = 2,
        Cast = 3,
        TravelStart = 4, TravelEnd = 5,
        Impact = 6,
        AuraStart = 7, AuraEnd = 8,
        AreaStart = 9, AreaEnd = 10,
        ChannelStart = 11, ChannelEnd = 12,
        OneShot = 13,                      // reserved: not raised
        // Our own meanings (retail's 14 to 17 are unknown)
        AreaHitStart = 14, AreaHitEnd = 15,         // a unit is hit by an instant area effect
        AreaAffectStart = 16, AreaAffectEnd = 17,   // a unit is inside a lasting area effect
    };

    enum class EndReason : uint32_t { None, Finished, Interrupted, Replaced, Removed, WorldLeave };

    enum class Phase : uint32_t { Precast, Travel, Aura, Area, Channel, AreaAffect };

    struct Context
    {
        uint32_t  spellId = 0;
        uint64_t  caster = 0;          // unit (or game object) that cast it; 0 = unknown
        uint64_t  target = 0;          // the one unit this event is about; 0 = none
        bool      hasPosition = false;
        float     position[3] = { 0.0f, 0.0f, 0.0f };
        uint32_t  durationMs = 0;      // PrecastStart only: the cast time
        uint32_t  missileIndex = 0;    // Travel and missile Impact
        int32_t   missileSlot = -1;    // Travel and missile Impact of a sidecar missile: its Missiles.csv Slot
        // Cast only. Valid during the callback: copy what must be kept.
        const uint64_t* hits = nullptr;
        uint32_t        hitCount = 0;
        const uint64_t* misses = nullptr;
        uint32_t        missCount = 0;
        // Filled by the hub
        uint64_t  instance = 0;        // the same on a Start and its End; unique for Cast and Impact
        EndReason reason = EndReason::None;
    };

    using Listener = void (*)(Event event, const Context& context, void* user);

    class Hub
    {
    public:
        void Subscribe(Listener fn, void* user) { if (fn) m_listeners.push_back({ fn, user }); }

        // A moment with no end (Cast, Impact).
        void Emit(Event event, Context c)
        {
            c.instance = ++m_next;
            Send(event, c);
        }

        // A start with its end right behind it, both with one instance id (AreaHit).
        void Pulse(Event start, Event end, Context c)
        {
            c.instance = ++m_next;
            Send(start, c);
            c.reason = EndReason::Finished;
            Send(end, c);
        }

        // Starts the instance at (phase, owner, slot). The same spell and token again is ignored; anything else
        // there is ended first (Replaced).
        void Begin(Phase phase, uint64_t owner, uint64_t slot, uint32_t token, Context c)
        {
            const Key key{ static_cast<uint32_t>(phase), owner, slot };
            auto it = m_active.find(key);
            if (it != m_active.end())
            {
                if (it->second.context.spellId == c.spellId && it->second.token == token) return;
                Finish(it, EndReason::Replaced);
            }
            c.instance = ++m_next;
            m_active[key] = { token, c };     // stored before the listeners run, so they may call back in
            Send(StartOf(phase), c);
        }

        // Ends it, if it runs. `token` 0 ends whatever is there; another value only the instance that has it.
        bool End(Phase phase, uint64_t owner, uint64_t slot, EndReason reason, uint32_t token = 0)
        {
            auto it = m_active.find(Key{ static_cast<uint32_t>(phase), owner, slot });
            if (it == m_active.end() || (token && it->second.token != token)) return false;
            Finish(it, reason);
            return true;
        }

        // Everything a unit (or area object) owns. Missiles have no owner here: they end on their own.
        void EndOwner(uint64_t owner, EndReason reason)
        {
            if (!owner) return;
            std::vector<Key> keys;
            for (const auto& kv : m_active) if (std::get<1>(kv.first) == owner) keys.push_back(kv.first);
            EndKeys(keys, reason);
        }

        void EndAll(EndReason reason)
        {
            std::vector<Key> keys;
            for (const auto& kv : m_active) keys.push_back(kv.first);
            EndKeys(keys, reason);
        }

        size_t ActiveCount() const { return m_active.size(); }

    private:
        using Key = std::tuple<uint32_t, uint64_t, uint64_t>;
        struct Active { uint32_t token; Context context; };
        struct Sub { Listener fn; void* user; };

        static Event StartOf(Phase p)
        {
            switch (p)
            {
                case Phase::Precast: return Event::PrecastStart;
                case Phase::Travel:  return Event::TravelStart;
                case Phase::Aura:    return Event::AuraStart;
                case Phase::Area:    return Event::AreaStart;
                case Phase::AreaAffect: return Event::AreaAffectStart;
                default:             return Event::ChannelStart;
            }
        }

        void Finish(std::map<Key, Active>::iterator it, EndReason reason)
        {
            const Event end = static_cast<Event>(static_cast<uint32_t>(StartOf(static_cast<Phase>(std::get<0>(it->first)))) + 1);
            Context c = it->second.context;
            c.reason = reason;
            m_active.erase(it);
            Send(end, c);
        }

        void EndKeys(const std::vector<Key>& keys, EndReason reason)
        {
            for (const Key& k : keys)
            {
                auto it = m_active.find(k);       // a listener may have ended it already
                if (it != m_active.end()) Finish(it, reason);
            }
        }

        void Send(Event event, const Context& c)
        {
            for (size_t i = 0; i < m_listeners.size(); ++i) m_listeners[i].fn(event, c, m_listeners[i].user);
        }

        std::map<Key, Active> m_active;
        std::vector<Sub>      m_listeners;
        uint64_t              m_next = 0;
    };
}
