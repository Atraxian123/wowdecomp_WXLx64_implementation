// Spell FX: the shader looks on units (edge glow, shadowy, gradient) and how they stack and fade. No engine headers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spellfx
{
    // Dissolve (11): fadeIn = time to go from cutStart to cutEnd, duration = hold, fadeOut = time back.
    // Outline (9): `radius` is the width in pixels, `intensity` the opacity.
    // `type` is the KitEffects EffectType: 7 shadowy, 12 edge glow, 16 gradient, 101 model fade (ours, not a retail type).
    // Model fade: `intensity` is the opacity left, `bottom` the height ramp (0 = none).
    struct Look
    {
        uint32_t type = 0;
        uint32_t colorA = 0xFFFFFF;       // glow and shadowy: the colour; gradient: the bottom colour (0xRRGGBB)
        uint32_t colorB = 0xFFFFFF;       // gradient: the top colour
        uint32_t parts = 0;               // ApplicationPoint bitmask; 0 = the whole model tree
        std::string texture;              // dissolve: the mask, whose alpha is compared with the cutoff
        int mapping = 0;                  // dissolve: 0 environment, 1 first UV set, 2 second UV set
        float cutStart = 0.0f, cutEnd = 1.0f, tileU = 1.0f, tileV = 1.0f;
        float radius = 5.0f, spin = 0.0f; // decal: half width in yards, degrees per second
        float intensity = 1.0f;           // glow: brightness; others: opacity
        float power = 2.0f;               // glow and shadowy: how tightly the effect hugs the edges
        float bottom = 0.0f, top = 1.0f;  // gradient: heights in the model, 0 = feet, 1 = head
        float fadeIn = 0.3f, fadeOut = 0.3f, duration = 1.0f;   // seconds; duration only for a row that plays once
    };

    // The ApplicationPoint bits, the same as WXL_GHOST_POINT_* (wxl_api.h).
    namespace part
    {
        constexpr uint32_t Mount = 1, Body = 2, MainHand = 4, OffHand = 8, Ranged = 16, Shield = 32, Quiver = 64, Other = 0x80000000u;
    }

    // The part of an item in a hand slot (inventory slot 15, 16, 17), attached at `link`.
    inline uint32_t PartOfSlot(uint32_t invSlot, uint32_t link)
    {
        if (invSlot == 15) return part::MainHand;
        if (invSlot == 16) return (link == 0 || link == 28) ? part::Shield : part::OffHand;
        if (invSlot == 17) return part::Ranged;
        return part::Other;
    }

    // Without a hand record: judged by the attachment point alone (as the ghost module does).
    inline uint32_t PartOfAttachment(uint32_t id)
    {
        switch (id)
        {
            case 0: case 28: return part::Shield;
            case 2: case 27: case 33: return part::OffHand;
            case 3: return part::Ranged;
            case 4: return part::Quiver;
            case 1: case 26: case 30: case 31: case 32: return part::MainHand;
            case 5: case 6: case 11: case 19: case 53: return part::Body;     // shoulders, helm, capes, buckle
            default: return part::Other;
        }
    }

    // `link(model, &parent, &attachId)` answers false for a model that is attached to nothing.
    // `hand(wearer, attachId)` answers the part of a held item recorded there, or 0.
    // `root` is the top of the unit's tree: the mount when `mounted`, else the character.
    template <class Link, class Hand>
    uint32_t PartOf(const void* model, const void* root, bool mounted, Link link, Hand hand)
    {
        if (model == root) return mounted ? part::Mount : part::Body;

        const void* chain[8];
        uint32_t attach[8];
        int n = 0;
        const void* at = model;
        bool reached = false;
        for (; n < 8 && at; ++n)
        {
            const void* parent = nullptr;
            if (!link(at, &parent, &attach[n]) || !parent) return part::Other;
            chain[n] = at;
            if (parent == root) { ++n; reached = true; break; }
            at = parent;
        }
        if (!reached) return part::Other;

        const void* wearer = mounted ? chain[n - 1] : root;     // the rider sits on the mount's seat
        const int item = mounted ? n - 2 : n - 1;               // the model attached to the character
        if (item < 0) return part::Body;
        const uint32_t held = hand(wearer, attach[item]);
        return held ? held : PartOfAttachment(attach[item]);
    }

    struct ActiveLook { uint32_t handle = 0; uint64_t unit = 0; Look look; uint32_t start = 0, stop = 0; bool stopping = false; float position[3] = { 0, 0, 0 }; };

    // Every look keeps its own strength: looks add up, none takes another's share. Times are milliseconds.
    class LookStack
    {
    public:
        static constexpr size_t kPerUnit = 8;

        uint32_t Add(uint64_t unit, const Look& look, uint32_t now, bool once)
        {
            size_t count = 0;
            for (const ActiveLook& a : m_looks) if (a.unit == unit) ++count;
            if (count >= (unit ? kPerUnit : kPerUnit * 8)) return 0;    // unit 0: places share one list

            ActiveLook a;
            a.handle = ++m_next; a.unit = unit; a.look = look; a.start = now;
            if (once) { a.stopping = true; a.stop = now + Ms(look.fadeIn + look.duration); }
            m_looks.push_back(a);
            return a.handle;
        }

        void Place(uint32_t handle, const float* at)
        {
            for (ActiveLook& a : m_looks)
                if (a.handle == handle) for (int i = 0; i < 3; ++i) a.position[i] = at[i];
        }

        // starts the fade out
        void Remove(uint32_t handle, uint32_t now)
        {
            for (ActiveLook& a : m_looks)
                if (a.handle == handle && !(a.stopping && Since(now, a.stop) >= 0)) { a.stopping = true; a.stop = now; }
        }

        static float Strength(const ActiveLook& a, uint32_t now)
        {
            const bool out = a.stopping && Since(now, a.stop) >= 0;
            const uint32_t at = out ? a.stop : now;
            float s = 1.0f;
            const uint32_t in = Ms(a.look.fadeIn);
            if (in && at - a.start < in) s = static_cast<float>(at - a.start) / in;
            if (out)
            {
                const uint32_t length = Ms(a.look.fadeOut);
                const float left = length ? 1.0f - static_cast<float>(now - a.stop) / length : 0.0f;
                s *= left > 0.0f ? left : 0.0f;
            }
            return s;
        }

        struct Fade { float alpha = 1.0f, ramp = 0.0f, strength = 0.0f; };

        // The model fade on a part of a unit; of several, the one that currently leaves the least opacity. strength 0 = none.
        Fade ModelFade(uint64_t unit, uint32_t partBit, uint32_t now) const
        {
            Fade best;
            float least = 1.0f;
            for (const ActiveLook& a : m_looks)
            {
                if (a.unit != unit || a.look.type != 101 || (a.look.parts && !(a.look.parts & partBit))) continue;
                const float s = Strength(a, now), left = 1.0f + (a.look.intensity - 1.0f) * s;
                if (s > 0.0f && left < least) { least = left; best = { a.look.intensity, a.look.bottom, s }; }
            }
            return best;
        }

        // The dissolve on a part of a unit: of several, the one with the highest cutoff. nullptr = none.
        const Look* Dissolve(uint64_t unit, uint32_t partBit, uint32_t now, float* cutoff) const
        {
            const Look* best = nullptr;
            float highest = 0.0f;
            for (const ActiveLook& a : m_looks)
            {
                if (a.unit != unit || a.look.type != 11 || (a.look.parts && !(a.look.parts & partBit))) continue;
                if (a.stopping && Since(now, a.stop) >= static_cast<int32_t>(Ms(a.look.fadeOut))) continue;   // over
                const float value = a.look.cutStart + (a.look.cutEnd - a.look.cutStart) * Strength(a, now);
                if (value > highest) { highest = value; best = &a.look; }
            }
            if (best && cutoff) *cutoff = highest;
            return best;
        }

        // drops the looks that have faded out
        void Expire(uint32_t now)
        {
            for (size_t i = m_looks.size(); i-- > 0;)
            {
                const ActiveLook& a = m_looks[i];
                if (a.stopping && Since(now, a.stop) >= static_cast<int32_t>(Ms(a.look.fadeOut)))
                    m_looks.erase(m_looks.begin() + i);
            }
        }

        void Clear() { m_looks.clear(); }
        const std::vector<ActiveLook>& All() const { return m_looks; }   // oldest first: the draw order

    private:
        static uint32_t Ms(float seconds) { return seconds > 0.0f ? static_cast<uint32_t>(seconds * 1000.0f) : 0u; }
        static int32_t Since(uint32_t now, uint32_t then) { return static_cast<int32_t>(now - then); }
        std::vector<ActiveLook> m_looks;
        uint32_t m_next = 0;
    };
}
