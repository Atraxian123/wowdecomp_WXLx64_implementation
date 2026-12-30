#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxArea.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace spellfx;

struct Seen { Event e; uint64_t inst; EndReason r; };
static void Record(Event e, const Context& c, void* u) { static_cast<std::vector<Seen>*>(u)->push_back({ e, c.instance, c.reason }); }

int main()
{
    Hub hub; std::vector<Seen> s; hub.Subscribe(&Record, &s);
    Context c; c.spellId = 133; c.caster = 7;

    hub.Begin(Phase::Precast, 7, 0, 2, c);
    hub.Begin(Phase::Precast, 7, 0, 2, c);                                   // duplicate: ignored
    assert(s.size() == 1 && s[0].e == Event::PrecastStart);
    assert(!hub.End(Phase::Precast, 7, 0, EndReason::Finished, 9));          // another cast's end: ignored
    assert(hub.End(Phase::Precast, 7, 0, EndReason::Interrupted, 2));
    assert(!hub.End(Phase::Precast, 7, 0, EndReason::Finished, 2));          // ends once
    assert(s.size() == 2 && s[1].e == Event::PrecastEnd && s[1].inst == s[0].inst && s[1].r == EndReason::Interrupted);

    s.clear();
    hub.Begin(Phase::Aura, 7, 3, 0, c);
    c.spellId = 116; hub.Begin(Phase::Aura, 7, 3, 0, c);                     // slot reused
    assert(s.size() == 3 && s[1].e == Event::AuraEnd && s[1].r == EndReason::Replaced && s[2].e == Event::AuraStart);

    s.clear();
    hub.Begin(Phase::Channel, 7, 0, 0, c);
    hub.Begin(Phase::Travel, 0, 1234, 0, c);
    hub.EndOwner(7, EndReason::Removed);                                     // aura and channel, not the missile
    assert(s.size() == 4 && hub.ActiveCount() == 1);
    hub.EndAll(EndReason::WorldLeave);
    assert(s.back().e == Event::TravelEnd && hub.ActiveCount() == 0);

    s.clear();
    hub.Pulse(Event::AreaHitStart, Event::AreaHitEnd, c);
    assert(s.size() == 2 && s[0].e == Event::AreaHitStart && s[1].e == Event::AreaHitEnd && s[0].inst == s[1].inst);
    hub.Begin(Phase::AreaAffect, 7, 3, 0, c);
    hub.EndOwner(7, EndReason::Removed);
    assert(s.size() == 4 && s[2].e == Event::AreaAffectStart && s[3].e == Event::AreaAffectEnd);

    const int32_t zone[3] = { 27, 0, 0 }, damage[3] = { 2, 0, 0 }, radius[3] = { 14, 0, 0 }, none[3] = { 0, 0, 0 };
    assert(IsZoneSpell(zone) && !IsBurstSpell(zone, radius));
    assert(!IsZoneSpell(damage) && IsBurstSpell(damage, radius) && !IsBurstSpell(damage, none));

    std::puts("spellfx hub: ok");
}
