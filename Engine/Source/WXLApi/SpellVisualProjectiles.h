// Which projectile(s) of a spell with a second projectile go this time. See SpellVisualHost.h and SpellVisualExtra.md.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Engine/Source/WXL/Event.h)
//
// Plain C++ over plain data (no client types), so it is tested off Windows (Tools/WxlModuleTest/spell_visual_projectile_test.cpp).
#pragma once

#include "Engine/Source/WXL/Sdk/wxl_api.h"
#include "Engine/Source/WXLApi/SpellVisualRender.h"

#include <cstdint>
#include <unordered_map>

namespace wxl::api::spellvisualhost
{
    class ProjectileTable
    {
    public:
        /// Replaces the table (and forgets the turns taken so far).
        void Set(const WxlSpellVisualProjectile* rows, uint32_t count)
        {
            m_rows.clear();
            m_turns.clear();
            for (uint32_t i = 0; rows && i < count; ++i)
                if (rows[i].visualId) m_rows[rows[i].visualId] = rows[i];
        }

        /// Takes the turn of an alternating spell (a plan made with advance = false said whose it was).
        void Advance(uint64_t caster, uint32_t spellId) { ++m_turns[TurnKey(caster, spellId)]; }

        /// Forgets the turns taken (the world was left).
        void ResetTurns() { m_turns.clear(); }

        size_t Size() const { return m_rows.size(); }

        /// The plan for one spell going off; false = no second projectile, the client does what it always did.
        /// `random` is any 32 random bits: only used by the random mode. With `advance` false the alternate mode shows whose turn it is
        /// without taking it (the cast has only begun); Advance() takes it when the spell goes off.
        bool Plan(uint64_t caster, uint32_t spellId, const int32_t* visualIds, int32_t primaryVisualId, bool reducedViolence, uint32_t random, ProjectilePlan& out, bool advance = true)
        {
            out = ProjectilePlan();
            if (m_rows.empty() || !visualIds) return false;

            // the row of the spell: its first SpellVisual id that has one (the same rule as the module's kits)
            const WxlSpellVisualProjectile* row = nullptr;
            for (int i = 0; i < 2 && !row; ++i)
            {
                if (visualIds[i] <= 0) continue;
                auto it = m_rows.find(static_cast<uint32_t>(visualIds[i]));
                if (it != m_rows.end()) row = &it->second;
            }
            if (!row) return false;

            // the second projectile: the row's own choice, else the spell's second SpellVisualID. With the violence setting below 2 the client
            // already uses that second id as the spell's visual, so it is not a second projectile then.
            int32_t second = static_cast<int32_t>(row->secondVisual);
            if (second <= 0 && visualIds[1] > 0 && !reducedViolence) second = visualIds[1];
            if (second <= 0 || second == primaryVisualId) return false;

            out.secondVisualId  = second;
            out.secondImpactKit = row->secondImpactKit;
            out.secondPrecastKit = row->secondPrecastKit;
            out.secondCastKit    = row->secondCastKit;
            out.secondMotion     = (row->flags & WXL_SPELLVISUAL_PROJ_SECOND_MOTION) != 0;
            if (row->flags & WXL_SPELLVISUAL_PROJ_RANDOM)
            {
                out.choice = (random & 1u) ? kProjectileSecondOnly : kProjectileFirstOnly;
            }
            else if (row->flags & WXL_SPELLVISUAL_PROJ_ALTERNATE)
            {
                out.alternate = true;
                if (m_turns.size() > 4096) m_turns.clear();     // a long session never grows this without bound
                const uint64_t key = TurnKey(caster, spellId);
                uint32_t turn = 0;                              // the same caster and spell: one, then the other, and so on
                if (advance) turn = m_turns[key]++;
                else { auto it = m_turns.find(key); if (it != m_turns.end()) turn = it->second; }
                out.choice = (turn & 1u) ? kProjectileSecondOnly : kProjectileFirstOnly;
            }
            else
            {
                out.choice = kProjectileBoth;
            }
            return true;
        }

    private:
        static uint64_t TurnKey(uint64_t caster, uint32_t spellId) { return caster ^ (static_cast<uint64_t>(spellId) * 0x9E3779B97F4A7C15ull); }

        std::unordered_map<uint32_t, WxlSpellVisualProjectile> m_rows;
        std::unordered_map<uint64_t, uint32_t> m_turns;
    };
}
