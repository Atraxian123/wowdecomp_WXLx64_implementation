// The ghost effects' state, with no engine in it: the library of effects, the entries units have and which one shows.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Tested on its own (Tools/WxlModuleTest/ghost_table_test.cpp). GhostHost.cpp puts the engine around it: unit guids become model
// handles there, and the clock is the client's millisecond clock.
#pragma once

#include "Engine/Source/WXL/Sdk/wxl_api.h"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace wxl::api
{
    class GhostTable
    {
    public:
        /// What shows on one unit at a moment: the effect and how far it has faded in or out (0..1).
        struct Shown { uint64_t unit; const WxlGhostEffect* fx; float fade; };

        void SetEffects(const WxlGhostEffect* effects, uint32_t count)
        {
            m_fx.clear();
            for (uint32_t i = 0; effects && i < count; ++i) m_fx[effects[i].id] = effects[i];
            if (!count) m_entries.clear();      // an empty library ends everything that ran
        }

        bool Known(uint32_t effectId) const { return m_fx.count(effectId) != 0; }

        /// 1 when the effect is known. The same (unit, token) again replaces that source's entry and keeps when it began.
        bool Apply(uint64_t unit, uint32_t token, uint32_t effectId, uint32_t durationMs, uint32_t nowMs)
        {
            if (!unit || !Known(effectId)) return false;
            for (Entry& e : m_entries)
                if (e.unit == unit && e.token == token)
                {
                    if (e.effect != effectId || e.released) e.start = nowMs;   // another effect (or one that was ending) starts over
                    e.effect = effectId;
                    e.end = durationMs ? nowMs + durationMs : 0;
                    e.released = 0;
                    return true;
                }
            if (m_entries.size() >= kMaxEntries) return false;
            m_entries.push_back({ unit, token, effectId, nowMs, durationMs ? nowMs + durationMs : 0, 0, ++m_seq });
            return true;
        }

        void Release(uint64_t unit, uint32_t token, uint32_t nowMs)
        {
            for (Entry& e : m_entries)
                if (e.unit == unit && e.token == token && !e.released) e.released = nowMs ? nowMs : 1u;
        }

        /// One Shown per unit that has an effect at `nowMs`, up to `max`; finished entries are dropped. The latest started entry of a unit
        /// wins, and when it has ended the one before it shows again.
        uint32_t Resolve(uint32_t nowMs, Shown* out, uint32_t max)
        {
            m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [&](const Entry& e) { return Finished(e, nowMs); }), m_entries.end());

            uint32_t n = 0;
            m_best.clear();
            for (size_t i = 0; i < m_entries.size(); ++i)
            {
                auto it = m_best.find(m_entries[i].unit);
                if (it == m_best.end()) m_best[m_entries[i].unit] = i;
                else if (Newer(m_entries[i], m_entries[it->second])) it->second = i;
            }
            for (const auto& kv : m_best)
            {
                if (n >= max) break;
                const Entry& e = m_entries[kv.second];
                auto fx = m_fx.find(e.effect);
                if (fx == m_fx.end()) continue;
                out[n++] = { e.unit, &fx->second, Fade(e, fx->second.fadeMs, nowMs) };
            }
            return n;
        }

        void Clear() { m_entries.clear(); }
        size_t Entries() const { return m_entries.size(); }

    private:
        static constexpr size_t kMaxEntries = 512;

        struct Entry { uint64_t unit; uint32_t token, effect, start, end, released; uint64_t seq; };

        uint32_t FadeMs(const Entry& e) const { auto it = m_fx.find(e.effect); return it == m_fx.end() ? 0u : it->second.fadeMs; }

        // the moment the entry stops being wanted: its duration, or the release, whichever came first (0 = not yet)
        static uint32_t Over(const Entry& e)
        {
            if (e.end && e.released) return static_cast<int32_t>(e.end - e.released) < 0 ? e.end : e.released;
            return e.end ? e.end : e.released;
        }

        bool Finished(const Entry& e, uint32_t now) const
        {
            if (!m_fx.count(e.effect)) return true;
            const uint32_t over = Over(e);
            return over && static_cast<int32_t>(now - over) >= static_cast<int32_t>(FadeMs(e));
        }

        static bool Newer(const Entry& a, const Entry& b)
        {
            const int32_t d = static_cast<int32_t>(a.start - b.start);
            return d > 0 || (d == 0 && a.seq > b.seq);
        }

        static float Fade(const Entry& e, uint32_t fadeMs, uint32_t now)
        {
            if (!fadeMs) return 1.0f;
            float in = static_cast<float>(static_cast<int32_t>(now - e.start)) / static_cast<float>(fadeMs);
            in = in < 0.0f ? 0.0f : (in > 1.0f ? 1.0f : in);
            float out = 1.0f;
            const uint32_t over = Over(e);
            if (over && static_cast<int32_t>(now - over) >= 0)
            {
                out = 1.0f - static_cast<float>(now - over) / static_cast<float>(fadeMs);
                out = out < 0.0f ? 0.0f : (out > 1.0f ? 1.0f : out);
            }
            return in * out;
        }

        std::unordered_map<uint32_t, WxlGhostEffect> m_fx;
        std::vector<Entry>                           m_entries;
        std::unordered_map<uint64_t, size_t>         m_best;
        uint64_t                                     m_seq = 0;
    };
}
