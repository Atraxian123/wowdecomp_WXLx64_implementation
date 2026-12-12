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
        /// One layer of what shows on one unit at a moment: the effect and its weight (0..1), which is how far it has faded in or out, cut down to
        /// what the layers drawn after it leave. A unit's layers come oldest first and their weights add up to at most 1: the rest is the unit's
        /// own, normal look. While one effect hands over to another the two are both there, one growing as the other shrinks.
        /// `scope` (WXL_GHOST_SCOPE_*) says which batches of the unit's model tree the layer is for: ALL (0) while no effect with an application point shows on the
        /// unit, else a bitmask of the parts (mount, body and armor, main hand, off hand, ranged, shield, quiver, and OTHER, the last bit, for the rest of the tree). Each part has its own set of
        /// layers: the effects with an application point that includes the part take their share first, then the effects of the whole unit with what is left. Parts
        /// that end up with the same layers share them (one Shown, the union of their bits). The host is the one that knows whether the unit is mounted (a unit that
        /// is not has no mount part).
        struct Shown { uint64_t unit; const WxlGhostEffect* fx; float fade; uint32_t ageMs; uint32_t scope; };     // ageMs: since the entry began on the unit (what a shifting color is measured from)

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
            const uint32_t end = durationMs ? nowMs + durationMs : 0;
            const uint32_t fadeIn = FadeMsOf(effectId);
            for (size_t i = 0; i < m_entries.size(); ++i)
            {
                if (m_entries[i].unit != unit || m_entries[i].token != token) continue;
                Entry old = m_entries[i];
                Entry& e = m_entries[i];
                if (e.effect != effectId)
                {
                    // another effect from the same source: the old one is not cut, it stays (as an entry of its own that nobody can release)
                    // until the new one has faded in, and fades out after that
                    e.effect = effectId; e.start = nowMs; e.end = end; e.released = 0; e.hold = 0; e.seq = ++m_seq;
                    if (!Finished(old, nowMs) && m_entries.size() < kMaxEntries)
                    {
                        old.token = kRetired;
                        if (!old.released) old.released = nowMs ? nowMs : 1u;
                        m_entries.push_back(old);
                    }
                }
                else if (e.released)
                {
                    // it was ending and is wanted again: it carries on from how visible it is now, it does not start from nothing
                    const float x = Fade(e, fadeIn, nowMs);
                    e.start = nowMs - static_cast<uint32_t>(x * static_cast<float>(fadeIn));
                    e.end = end; e.released = 0; e.hold = 0;
                }
                else e.end = end;
                HoldOthers(unit, token, effectId, fadeIn, nowMs);
                return true;
            }
            if (m_entries.size() >= kMaxEntries) return false;
            m_entries.push_back({ unit, token, effectId, nowMs, end, 0, 0, ++m_seq });
            HoldOthers(unit, token, effectId, fadeIn, nowMs);
            return true;
        }

        void Release(uint64_t unit, uint32_t token, uint32_t nowMs)
        {
            for (Entry& e : m_entries)
                if (e.unit == unit && e.token == token && !e.released)
                {
                    e.released = nowMs ? nowMs : 1u;
                    // an effect that competes with this one for a part of the unit (see Interact) and started after it is still fading in: it takes over, and this one stays
                    // until that is done
                    for (const Entry& n : m_entries)
                        if (n.unit == unit && &n != &e && Newer(n, e) && Interact(n.effect, e.effect)) Extend(e.hold, n.start + FadeMsOf(n.effect));
                }
        }

        /// The layers of every unit that has an effect at `nowMs`, up to `max`; finished entries are dropped. The latest started entry of a unit
        /// takes as much as it has faded in; what is left goes to the entry before it, and so on, so the layers of a unit add up to 1 (or less
        /// when the effects themselves fade to nothing) whatever hands over to what, and the unit is never left bare in between. The layers of
        /// a unit come oldest first, which is the order to draw them in.
        /// Effects with an application point (WxlGhostEffect::applicationPoint != 0) are a second kind on the same unit: on the parts they name they come before the
        /// effects of the whole unit, whenever they started (they are the first to take their share, the whole-unit effects get what is left, so one fading in hands
        /// the part over to it and one fading out hands it back), and the parts they do not name only get the whole-unit effects. See Shown::scope.
        uint32_t Resolve(uint32_t nowMs, Shown* out, uint32_t max)
        {
            m_entries.erase(std::remove_if(m_entries.begin(), m_entries.end(), [&](const Entry& e) { return Finished(e, nowMs); }), m_entries.end());

            uint32_t n = 0;
            m_byUnit.clear();
            for (size_t i = 0; i < m_entries.size(); ++i) m_byUnit[m_entries[i].unit].push_back(i);
            for (auto& kv : m_byUnit)
            {
                std::vector<size_t>& idx = kv.second;
                std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return Newer(m_entries[a], m_entries[b]); });   // newest first
                std::vector<size_t> whole, specific;    // the effects of the whole unit, and the ones with an application point
                for (size_t i : idx) (PointOf(m_entries[i].effect) ? specific : whole).push_back(i);

                if (!AnyVisible(specific, nowMs))
                {
                    n = Layers(whole, WXL_GHOST_SCOPE_ALL, nowMs, out, n, max);
                    continue;
                }
                // one list per part: the specific effects that are on the part (newest first), then the whole-unit ones; parts with the same list are one group
                struct Group { std::vector<size_t> order; uint32_t scope; };
                std::vector<Group> groups;
                for (uint32_t part : { WXL_GHOST_SCOPE_MOUNT, WXL_GHOST_SCOPE_BODY, WXL_GHOST_SCOPE_MAINHAND, WXL_GHOST_SCOPE_OFFHAND, WXL_GHOST_SCOPE_RANGED, WXL_GHOST_SCOPE_SHIELD,
                                      WXL_GHOST_SCOPE_QUIVER, WXL_GHOST_SCOPE_OTHER })
                {
                    std::vector<size_t> order;
                    for (size_t i : specific) if (PointOf(m_entries[i].effect) & part) order.push_back(i);
                    order.insert(order.end(), whole.begin(), whole.end());
                    auto g = std::find_if(groups.begin(), groups.end(), [&](const Group& x) { return x.order == order; });
                    if (g != groups.end()) g->scope |= part;
                    else groups.push_back({ std::move(order), part });
                }
                for (const Group& g : groups) n = Layers(g.order, g.scope, nowMs, out, n, max);
            }
            return n;
        }

        void Clear() { m_entries.clear(); }
        size_t Entries() const { return m_entries.size(); }

    private:
        static constexpr size_t kMaxEntries = 512;

        // `hold`: while another effect is still fading in over this one, this one is not let go (0 = nothing holds it)
        struct Entry { uint64_t unit; uint32_t token, effect, start, end, released, hold; uint64_t seq; };
        static constexpr uint32_t kRetired = 0xFFFFFFFFu;     // the token of what a source's earlier effect becomes when the source takes another one

        /// The effect's application point, cut to the bits that are assigned: 0 = the whole unit.
        uint32_t PointOf(uint32_t effectId) const { auto it = m_fx.find(effectId); return it == m_fx.end() ? 0u : (it->second.applicationPoint & WXL_GHOST_POINT_MASK); }

        /// Two effects hand over to each other (the older stays until the newer has faded in) when they compete for some part of the unit: both are for the whole unit, or
        /// both have application points that share a bit. An effect with an application point and one of the whole unit do not: the first always comes before the second
        /// on its parts, so the second is not kept waiting for it, and neither is the first for the second.
        bool Interact(uint32_t a, uint32_t b) const
        {
            const uint32_t pa = PointOf(a), pb = PointOf(b);
            return (!pa && !pb) || (pa & pb) != 0;
        }

        // true when one of the entries has something showing at `nowMs`
        bool AnyVisible(const std::vector<size_t>& order, uint32_t nowMs) const
        {
            for (size_t i : order)
            {
                const Entry& e = m_entries[i];
                auto fx = m_fx.find(e.effect);
                if (fx != m_fx.end() && Fade(e, fx->second.fadeMs, nowMs) > 0.0f) return true;
            }
            return false;
        }

        // The entries in `order` (the one that takes its share first, first) as layers: each takes as much as it has faded in out of what is left, from 1.
        // Appended to `out` from `n`, oldest first (the order to draw them in); returns the new count.
        uint32_t Layers(const std::vector<size_t>& order, uint32_t scope, uint32_t nowMs, Shown* out, uint32_t n, uint32_t max) const
        {
            const uint32_t first = n;
            float remaining = 1.0f;
            for (size_t i : order)
            {
                if (remaining <= 0.0f || n >= max) break;
                const Entry& e = m_entries[i];
                auto fx = m_fx.find(e.effect);
                if (fx == m_fx.end()) continue;
                const float w = std::min(Fade(e, fx->second.fadeMs, nowMs), remaining);
                if (w <= 0.0f) continue;
                remaining -= w;
                out[n++] = { e.unit, &fx->second, w, nowMs - e.start, scope };
            }
            std::reverse(out + first, out + n);
            return n;
        }

        uint32_t FadeMsOf(uint32_t effectId) const { auto it = m_fx.find(effectId); return it == m_fx.end() ? 0u : it->second.fadeMs; }
        uint32_t FadeMs(const Entry& e) const { return FadeMsOf(e.effect); }

        static void Extend(uint32_t& hold, uint32_t until)
        {
            if (!hold || static_cast<int32_t>(until - hold) > 0) hold = until ? until : 1u;
        }

        // a new entry came: every other entry of the unit that competes with it for a part (see Interact: an effect of the whole unit and one with an application
        // point do not hand over to each other, so one that ends is not kept waiting for the other to fade in) is kept until it has faded in (it matters once they are ended)
        void HoldOthers(uint64_t unit, uint32_t token, uint32_t effectId, uint32_t fadeIn, uint32_t nowMs)
        {
            for (Entry& e : m_entries)
                if (e.unit == unit && e.token != token && Interact(e.effect, effectId)) Extend(e.hold, nowMs + fadeIn);
        }

        // the moment the entry stops being wanted: its duration, or the release, whichever came first, and not before what holds it (0 = not yet)
        static uint32_t Over(const Entry& e)
        {
            uint32_t over = e.end ? e.end : e.released;
            if (e.end && e.released) over = static_cast<int32_t>(e.end - e.released) < 0 ? e.end : e.released;
            if (over && e.hold && static_cast<int32_t>(e.hold - over) > 0) over = e.hold;
            return over;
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
        std::unordered_map<uint64_t, std::vector<size_t>> m_byUnit;
        uint64_t                                     m_seq = 0;
    };
}
