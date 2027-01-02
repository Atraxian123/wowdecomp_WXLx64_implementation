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
    uint32_t next = 0, models = 0, sounds = 0, stops = 0, procs = 0, anims = 0, shakes = 0, looks = 0, beams = 0, unitSounds = 0, screens = 0, decals = 0, beamTargets = 0;
    uint32_t StartModel(const ModelRequest& r) override { ++models; return r.once ? 0 : ++next; }
    uint32_t StartSound(const SoundRequest& r) override { ++sounds; return r.once ? 0 : ++next; }
    uint32_t StartProcedure(const ProcedureRequest& r) override { ++procs; return r.once ? 0 : ++next; }
    uint32_t StartAnimation(const AnimationRequest& r) override { ++anims; return r.once ? 0 : ++next; }
    uint32_t StartBeam(const BeamRequest& r) override { ++beams; beamTargets = static_cast<uint32_t>(r.targets.size()); return r.once ? 0 : ++next; }
    void PlayUnitSound(uint64_t, uint32_t) override { ++unitSounds; }
    uint32_t StartScreen(uint64_t, uint32_t, bool once) override { ++screens; return once ? 0 : ++next; }
    uint32_t StartDecal(const DecalRequest& r) override { ++decals; return r.once ? 0 : ++next; }
    uint32_t StartLook(const LookRequest& r) override { ++looks; return r.once ? 0 : ++next; }
    void PlayShake(const ShakeRequest&) override { ++shakes; }
    void Stop(uint32_t) override { ++stops; }
    uint32_t Random() override { return 0; }
    uint32_t clock = 0, missiles = 0;
    bool Position(uint64_t, float (&o)[3]) override { o[0] = o[1] = o[2] = 0; return true; }
    float SpellRadius(uint32_t) override { return 8.0f; }
    void FireMissile(uint64_t, uint32_t, uint64_t, const float*, const MissileRow&, const char*, float) override { ++missiles; }
    uint32_t Now() override { return clock; }
    long stacks = 0, relation = 8; bool knows = false;
    bool Ask(Query q, uint64_t, long, long& a) override
    {
        if (q == Query::AuraStacks) { a = stacks; return true; }
        if (q == Query::Relation) { a = relation; return true; }
        if (q == Query::Spell) { a = 1; return knows; }
        return false;
    }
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

    assert(data.looks.size() == 9 && (data.looks[{ 16, 1 }].colorA == 0x0040FF));
    data.kits[1000] = { { 12, 1, 19, 1.0f }, { 7, 1, 19, 1.0f }, { 16, 1, 19, 1.0f } };
    Fake f4; Dispatcher d4(data, f4);
    d4.OnEvent(Event::PrecastStart, start);
    assert(f4.looks == 3 && d4.ActiveCount() == 3);

    data.kits[1000] = { { 13, 5, 19, 1.0f }, { 10, 0, 19, 1.0f }, { 19, 1, 19, 1.0f }, { 20, 1, 19, 1.0f } };
    data.events[500] = { { 11, 12, 2, 1000, -1 } };
    Fake f5; Dispatcher d5(data, f5);
    d5.OnEvent(Event::ChannelStart, start);
    assert(f5.beams == 1 && f5.beamTargets == 1 && f5.unitSounds == 1 && f5.screens == 1 && f5.decals == 1);
    assert(d5.ActiveCount() == 3);
    d5.OnEvent(Event::ChannelEnd, start);
    assert(f5.stops == 3);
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

// conditions: tiers by stacks, OR groups, unknown facts, and swapping while an aura lasts
static void TestConditions()
{
    Data data = LoadData([](const char* name) -> std::string {
        const std::string n = name;
        if (n == "Conditions.csv") return "ConditionID;Type;Target;Value1;Value2;Compare;Negate;ElseGroup\n"
            "1;aura;caster;90051;1;>=;0;0\n2;aura;caster;90051;3;>=;0;0\n"
            "3;spell;caster;5;;;1;0\n4;relation;target;friend;;;0;1\n4;relation;target;enemy;;;0;2\n";
        if (n == "Spells.csv") return "SpellID;VisualID;Priority;ConditionID1\n50;1;1;1\n50;3;3;2\n60;6;0;3\n70;7;0;4\n";
        if (n == "Events.csv") return "VisualID;StartEvent;EndEvent;Target;KitID\n1;7;8;2;1\n3;7;8;2;3\n";
        if (n == "KitEffects.csv") return "KitID;EffectType;Ref\n1;5;11\n3;5;13\n3;5;14\n";
        return "";
    });
    Fake f; Dispatcher d(data, f);
    assert(!d.Handles(50, 7));                          // no row passes: stock
    Context c; c.spellId = 50; c.caster = 7; c.target = 7; c.instance = 1;
    f.stacks = 0; d.OnEvent(Event::AuraStart, c); assert(d.ActiveCount() == 0);
    f.stacks = 1; d.Tick(); assert(d.ActiveCount() == 1 && d.Handles(50, 7));
    d.Tick(); assert(f.sounds == 1);                    // unchanged: nothing restarts
    f.stacks = 3; d.Tick(); assert(d.ActiveCount() == 2 && f.stops == 1);
    d.OnEvent(Event::AuraEnd, c); assert(d.ActiveCount() == 0);
    d.Tick(); assert(d.ActiveCount() == 0);
    assert(!d.Handles(60, 7));                          // unknowable, even though negated
    f.knows = true; assert(!d.Handles(60, 7));          // known, and the negation fails it
    d.Decide(7, 70, 9); assert(d.Handles(70, 7));       // second ElseGroup: enemy
    f.relation = 2; d.Decide(7, 70, 9); assert(!d.Handles(70, 7));
}

static void TestOffsets()
{
    Data data = LoadData([](const char* name) -> std::string {
        const std::string n = name;
        if (n == "Spells.csv") return "SpellID;VisualID\n50;1\n";
        if (n == "Events.csv") return "VisualID;StartEvent;EndEvent;Target;KitID;StartOffsetMs;EndOffsetMs\n"
            "1;1;2;1;1;500;200\n1;1;13;1;2;800;0\n1;3;13;1;2;300;0\n";
        if (n == "KitEffects.csv") return "KitID;EffectType;Ref\n1;5;11\n2;5;12\n";
        return "";
    });
    Fake f; Dispatcher d(data, f);
    Context c; c.spellId = 50; c.caster = 7; c.instance = 1;

    d.OnEvent(Event::PrecastStart, c); d.Advance();
    assert(f.sounds == 0 && d.WaitingCount() == 2);
    f.clock = 500; d.Advance(); assert(f.sounds == 1 && d.ActiveCount() == 1);
    f.clock = 600; c.reason = EndReason::Interrupted; d.OnEvent(Event::PrecastEnd, c);
    assert(f.stops == 0 && d.WaitingCount() == 0);                       // the late once row is dropped
    f.clock = 799; d.Advance(); assert(f.stops == 0);
    f.clock = 800; d.Advance(); assert(f.stops == 1 && d.ActiveCount() == 0);

    f.clock = 1000; c.instance = 2; d.OnEvent(Event::PrecastStart, c);
    f.clock = 1100; d.OnEvent(Event::PrecastEnd, c);                     // would stop at 1300, before its start at 1500
    f.clock = 2000; d.Advance(); assert(f.sounds == 1 && d.WaitingCount() == 0);

    d.OnEvent(Event::Cast, c); f.clock = 2300; d.Advance(); assert(f.sounds == 2);
}

static void TestRepeaters()
{
    Data data = LoadData([](const char* name) -> std::string {
        const std::string n = name;
        if (n == "Spells.csv") return "SpellID;VisualID\n50;1\n";
        if (n == "Events.csv") return "VisualID;StartEvent;EndEvent;Target;KitID\n1;9;10;3;1\n1;3;13;2;2\n1;6;13;2;2\n";
        if (n == "KitEffects.csv") return "KitID;EffectType;Ref\n1;8;1\n2;17;1\n";
        if (n == "EffectNames.csv") return "EffectNameID;ModelPath\n1;a.mdx\n";
        if (n == "EmissionEffects.csv") return "ID;EffectNameID;IntervalMs;Count;Pattern\n1;1;100;3;ring\n";
        if (n == "BarrageEffects.csv") return "ID;EffectNameID;Count;IntervalMs\n1;1;3;100\n";
        return "";
    });
    Fake f; Dispatcher d(data, f);
    Context area; area.spellId = 50; area.caster = 7; area.hasPosition = true; area.instance = 1;
    d.OnEvent(Event::AreaStart, area);
    for (f.clock = 0; f.clock <= 250; f.clock += 10) d.Advance();
    assert(f.models == 9);                                   // at 0, 100 and 200, three each
    d.OnEvent(Event::AreaEnd, area);
    assert(d.RepeaterCount() == 0 && d.ActiveCount() == 0 && f.stops == 0);

    Context cast; cast.spellId = 50; cast.caster = 7; cast.target = 9;
    d.OnEvent(Event::Cast, cast);
    for (f.clock = 1000; f.clock <= 2000; f.clock += 10) d.Advance();
    assert(f.missiles == 3 && d.RepeaterCount() == 0);
    d.OnEvent(Event::Impact, cast);                          // never from a missile event
    assert(d.RepeaterCount() == 0);
}

int main()
{
    TestRepeaters();
    TestOffsets();
    TestConditions();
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
