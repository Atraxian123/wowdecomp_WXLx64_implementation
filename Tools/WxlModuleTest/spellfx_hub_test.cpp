#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxHub.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxArea.h"
#include "WoW/Source/Magic/MagicClient/SpellFx/SpellFxDispatcher.h"
#include <cassert>
#include <fstream>
#include <cstdio>
#include <vector>
using namespace spellfx;

struct Seen { Event e; uint64_t inst; EndReason r; };
static void Record(Event e, const Context& c, void* u) { static_cast<std::vector<Seen>*>(u)->push_back({ e, c.instance, c.reason }); }

struct Fake : Backend
{
    uint32_t next = 0, models = 0, sounds = 0, stops = 0, procs = 0, anims = 0, shakes = 0, looks = 0;
    uint32_t StartModel(const ModelRequest& r) override { ++models; return r.once ? 0 : ++next; }
    uint32_t StartSound(const SoundRequest& r) override { ++sounds; return r.once ? 0 : ++next; }
    uint32_t StartProcedure(const ProcedureRequest& r) override { ++procs; return r.once ? 0 : ++next; }
    uint32_t StartAnimation(const AnimationRequest& r) override { ++anims; return r.once ? 0 : ++next; }
    uint32_t StartLook(const LookRequest& r) override { ++looks; return r.once ? 0 : ++next; }
    void PlayShake(const ShakeRequest&) override { ++shakes; }
    void Stop(uint32_t) override { ++stops; }
    uint32_t Random() override { return 0; }
};

// the shipped placeholder tables, with their commented spell row switched on
static void TestDispatcher()
{
    Data data = LoadData([](const char* name) {
        std::ifstream in(std::string("SpellFx/") + name);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const size_t at = text.find("#90073");
        if (at != std::string::npos) text.erase(at, 1);
        return text;
    });
    assert(data.spells.count(90073) && data.kits.size() == 3 && data.missiles[100].size() == 1);

    Fake fake; Dispatcher d(data, fake); Hub hub;
    hub.Subscribe([](Event e, const Context& c, void* u) { static_cast<Dispatcher*>(u)->OnEvent(e, c); }, &d);
    Context c; c.spellId = 90073; c.caster = 1; c.target = 2;

    hub.Begin(Phase::Precast, 1, 0, 1, c);
    assert(fake.models == 2 && fake.sounds == 1 && d.ActiveCount() == 3);
    hub.End(Phase::Precast, 1, 0, EndReason::Finished, 1);
    assert(fake.stops == 3 && d.ActiveCount() == 0);
    hub.Emit(Event::Cast, c);
    hub.Emit(Event::Impact, c);
    assert(fake.models == 3 && fake.sounds == 3 && d.ActiveCount() == 0);
    assert(d.Missiles(1, 90073).size() == 1 && !d.Handles(133));

    // effect type 1 starts a procedure and its end event stops it
    assert(data.procedures.size() == 4 && data.procedures[2].proc == 14 && data.procedures[2].param[2] == 0.5f);
    data.kits[1000] = { { 1, 1, 19, 1.0f } };
    Fake f2; Dispatcher d2(data, f2); Context start = c; start.instance = 9;
    d2.OnEvent(Event::PrecastStart, start);
    assert(f2.procs == 1 && d2.ActiveCount() == 1);
    d2.OnEvent(Event::PrecastEnd, start);
    assert(f2.stops == 1 && d2.ActiveCount() == 0);

    // animations are held until the end event; shakes need no stop
    assert(!d2.Animates(90073));
    data.kits[1000] = { { 6, 51, 19, 1.0f }, { 3, 2, 19, 1.0f } };
    Fake f3; Dispatcher d3(data, f3);
    assert(d3.Animates(90073));
    d3.OnEvent(Event::PrecastStart, start);
    assert(f3.anims == 1 && f3.shakes == 1 && d3.ActiveCount() == 1);
    d3.OnEvent(Event::PrecastEnd, start);
    assert(f3.stops == 1);

    assert(data.looks.size() == 7 && (data.looks[{ 16, 1 }].colorA == 0x0040FF));
    data.kits[1000] = { { 12, 1, 19, 1.0f }, { 7, 1, 19, 1.0f }, { 16, 1, 19, 1.0f } };
    Fake f4; Dispatcher d4(data, f4);
    d4.OnEvent(Event::PrecastStart, start);
    assert(f4.looks == 3 && d4.ActiveCount() == 3);
}

// which part of a mounted character a model belongs to
static void TestParts()
{
    int mount = 0, rider = 0, weapon = 0, enchant = 0, helm = 0;
    auto link = [&](const void* m, const void** parent, uint32_t* id) {
        if (m == &rider) { *parent = &mount; *id = 0; return true; }
        if (m == &weapon) { *parent = &rider; *id = 1; return true; }
        if (m == &enchant) { *parent = &weapon; *id = 0; return true; }
        if (m == &helm) { *parent = &rider; *id = 11; return true; }
        return false;
    };
    auto none = [](const void*, uint32_t) { return 0u; };
    assert(PartOf(&mount, &mount, true, link, none) == part::Mount);
    assert(PartOf(&rider, &mount, true, link, none) == part::Body);
    assert(PartOf(&helm, &mount, true, link, none) == part::Body);
    assert(PartOf(&weapon, &mount, true, link, none) == part::MainHand);
    assert(PartOf(&enchant, &mount, true, link, none) == part::MainHand);   // follows its weapon
    assert(PartOfSlot(16, 0) == part::Shield && PartOfSlot(16, 2) == part::OffHand);
}

// looks stack, each with its own fade
static void TestLooks()
{
    LookStack s;
    Look l; l.type = 12; l.fadeIn = 1.0f; l.fadeOut = 1.0f; l.duration = 2.0f;
    const uint32_t a = s.Add(7, l, 1000, false);
    s.Add(7, l, 1500, false);
    assert(s.All().size() == 2);
    assert(LookStack::Strength(s.All()[0], 1500) == 0.5f && LookStack::Strength(s.All()[0], 3000) == 1.0f);
    assert(LookStack::Strength(s.All()[1], 3000) == 1.0f);                  // the second takes nothing from the first
    s.Remove(a, 4000);
    assert(LookStack::Strength(s.All()[0], 4500) == 0.5f);
    s.Expire(5000);
    assert(s.All().size() == 1);
    s.Clear();
    s.Add(7, l, 0, true);                                                   // once: in 1 s, held 2 s, out 1 s
    assert(LookStack::Strength(s.All()[0], 2000) == 1.0f && LookStack::Strength(s.All()[0], 3500) == 0.5f);
    s.Expire(4000);
    assert(s.All().empty());
    Look v; v.type = 11; v.fadeIn = 1.0f; v.fadeOut = 0.0f; v.cutStart = 0.0f; v.cutEnd = 1.0f;
    float cut = 0.0f;
    const uint32_t h = s.Add(9, v, 0, false);
    assert(!s.Dissolve(9, part::Body, 0, &cut));                           // nothing is cut at the start
    assert(s.Dissolve(9, part::Body, 500, &cut) && cut == 0.5f);
    assert(s.Dissolve(9, part::Body, 5000, &cut) && cut == 1.0f);
    s.Remove(h, 5000);
    assert(!s.Dissolve(9, part::Body, 5000, &cut));                        // ReturnMs 0: back at once
    s.Clear();
    v.cutStart = 1.0f; v.cutEnd = 0.0f; s.Add(9, v, 0, false);             // appear
    assert(s.Dissolve(9, part::Body, 0, &cut) && cut == 1.0f && !s.Dissolve(9, part::Body, 2000, &cut));
    s.Clear();
    Look f; f.type = 101; f.intensity = 0.25f; f.fadeIn = 0.0f; f.parts = part::Body;
    s.Add(7, f, 0, false);
    assert(s.ModelFade(7, part::Body, 10).alpha == 0.25f && s.ModelFade(7, part::Body, 10).strength == 1.0f);
    assert(s.ModelFade(7, part::Mount, 10).strength == 0.0f && s.ModelFade(8, part::Body, 10).strength == 0.0f);
}

int main()
{
    TestLooks();
    TestParts();
    TestDispatcher();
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
