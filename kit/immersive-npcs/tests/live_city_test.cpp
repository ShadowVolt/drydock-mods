// SPDX-License-Identifier: MIT
// Cities in the running game: the street net and its people on ring sections, globes and gas giants, from the street
// and from the air, by day and at night. The mock host keeps its own idea of each world, by the game's formulas.

#include "identity.h"
#include "live_crowd.h"
#include "live_city_mock.h"
#include "street_net.h"
#include "world_shape.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern "C" {
const OsmHost* osm_host = nullptr;
}

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            ++g_failures;                                                             \
        }                                                                             \
    } while (0)

using mock::World;
mock::City g;

OsmArchetype archetypeOf(const std::string&, uint32_t outfit) { return outfit + 1u; }

std::vector<std::string> g_requested_species;
std::map<std::pair<std::string, uint32_t>, OsmArchetype> g_species_archetypes;

OsmArchetype recordingArchetypeOf(const std::string& species, uint32_t outfit) {
    g_requested_species.push_back(species);
    const auto key = std::make_pair(species, outfit);
    auto it = g_species_archetypes.find(key);
    if (it != g_species_archetypes.end()) return it->second;
    const OsmArchetype h = static_cast<OsmArchetype>(g_species_archetypes.size() + 1u);
    g_species_archetypes[key] = h;
    return h;
}

struct Run {
    npc::LiveCrowd crowd;
    npc::IdentityStore ids;
    npc::LiveCrowd::Viewer view;
    npc::LiveCrowd::Setup setup;
    npc::LocalClock clock;
    double now = 10.0;

    Run() {
        setup.ids = &ids;
        setup.density = npc::Density::High;
        setup.archetype = &archetypeOf;
        view.valid = true;
        view.on_foot = true;
    }
    npc::WorldShape shape() const { return npc::WorldShape(g.w.kind, double(float(g.w.radius))); }
    void at(double e, double n, double up_ft) { g.w.place(e, n, g.ground(e, n) + up_ft, view.pos); }
    void tick(double dt = 1.0 / 60.0) {
        now += dt;
        crowd.tick(now, shape(), g.city, 0xC1710007ull, clock, view, setup);
    }
    void run(double seconds, double dt = 1.0 / 30.0) {
        for (double t = 0; t < seconds; t += dt) tick(dt);
    }
};

using At = std::array<float, 3>;
At drawn(const Run& r, size_t i) {
    const auto& x = r.crowd.instances()[i].xform;
    return { x[3], x[7], x[11] };
}
double apart(const At& a, const float* b) {
    return std::sqrt(std::pow(a[0] - b[0], 2) + std::pow(a[1] - b[1], 2) + std::pow(a[2] - b[2], 2));
}

float angleTo(const float a[3], const double b[3]) {
    const double d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    return float(std::acos(std::max(-1.0, std::min(1.0, d))) * 180.0 / mock::kPi);
}

// Everybody stands on the ground, upright by the game's own "up", and outside of buildings.
void checkPlaces(const Run& r, const char* what) {
    using Act = npc::LiveCrowd::Person::Act;
    uint32_t n = 0, off = 0, tilted = 0, inside = 0;
    for (size_t i = 0; i < r.crowd.people().size(); ++i) {
        const auto& p = r.crowd.people()[i];
        const At at = drawn(r, i);
        double e, nn, ea[3], no[3], up[3];
        g.w.flat(at.data(), e, nn);
        g.w.basis(e, nn, ea, no, up);
        ++n;
        const bool door = p.act == Act::Emerging || p.act == Act::Entering;
        const double d = g.standsOff(at.data());
        if (std::fabs(d) > (p.near ? 0.7 : 2.0) && !door) {
            if (off < 3) std::fprintf(stderr, "  %s: %.2f ft off the ground at %.0f, %.0f (near %d, act %d)\n", what, d, e, nn, int(p.near), int(p.act));
            ++off;
        }
        const auto& x = r.crowd.instances()[i].xform;
        float iu[3] = { x[2], x[6], x[10] };
        const float l = std::sqrt(iu[0] * iu[0] + iu[1] * iu[1] + iu[2] * iu[2]);
        for (float& c : iu) c /= l;
        if (angleTo(iu, up) > 1.5f) ++tilted;
        if (!door && g.inBuilding(at.data(), 1.5)) ++inside;
    }
    CHECK(n > 0);
    CHECK(off <= n / 100);
    CHECK(tilted == 0);
    if (inside > n / 50) std::fprintf(stderr, "  %s: %u of %u inside buildings\n", what, inside, n);
    CHECK(inside <= n / 50);
}

uint32_t within(const Run& r, float ft) {
    uint32_t n = 0;
    for (size_t i = 0; i < r.crowd.people().size(); ++i) n += apart(drawn(r, i), r.view.pos) < ft;
    return n;
}

void testShapes() {
    for (const World& w : { World{ 2, 2818897.64, 0, 0, 50000, 700 }, World{ 2, 2818897.64, 0, 0, 0, 0 },
                            World{ 1, 20997, 0, 1.0, 0, 0 }, World{ 1, 20997, mock::kPi / 2, 0, 0, 0 }, World{ 1, 1640, 0.8, -2.0, 0, 0 },
                            World{ 1, 20997, -1.1, 2.5, 0, 0 }, World{ 1, 20997, -mock::kPi / 2, 0, 0, 0 }, World{ 3, 131000, 0.4, 3.0, 0, 0 } }) {
        const npc::WorldShape s(w.kind, double(float(w.radius)));
        for (double e : { -900.0, 0.0, 400.0 }) {
            for (double n : { -300.0, 0.0, 1000.0 }) {
                float p[3], u[3], ea[3], no[3], uu[3], q[3];
                double be[3], bn[3], bu[3];
                w.place(e, n, 123.0, p);
                w.basis(e, n, be, bn, bu);
                s.up(p, u);
                CHECK(angleTo(u, bu) < 0.03f);
                CHECK(std::fabs(s.altitude(p) - 123.0) < 0.3);
                s.atAltitude(p, 200.0, q);
                CHECK(std::fabs(s.altitude(q) - 200.0) < 0.05);
                s.compass(p, ea, no, uu);
                CHECK(std::fabs(ea[0] * no[0] + ea[1] * no[1] + ea[2] * no[2]) < 1e-3f);
                CHECK(std::fabs(ea[0] * ea[0] + ea[1] * ea[1] + ea[2] * ea[2] - 1.0f) < 2e-3f);
                CHECK(std::fabs(ea[0] * no[1] - ea[1] * no[0] - uu[2]) < 1e-3f); // right-handed
            }
        }
    }
}

void testEveryWorld() {
    struct Case { const char* name; World w; };
    for (const Case& c : { Case{ "ring", { 2, 2818897.64, 0, 0, 40000, -3000 } }, Case{ "ring middle", { 2, 2818897.64, 0, 0, 0, 0 } },
                           Case{ "equator", { 1, 20997, 0, 0.7, 0, 0 } }, Case{ "pole", { 1, 20997, mock::kPi / 2, 0, 0, 0 } },
                           Case{ "middle", { 1, 20997, 0.8, -2, 0, 0 } }, Case{ "south", { 1, 42000, -1.1, 2.5, 0, 0 } },
                           Case{ "small moon", { 1, 3280, 0.3, 1, 0, 0 } }, Case{ "gas giant", { 3, 131000, 0.5, 1, 0, 0 } } }) {
        g.reset(c.w);
        g.bigCity();
        Run r;
        r.at(10, 60, 0);
        r.run(8);
        CHECK(r.crowd.settled());
        CHECK(r.crowd.people().size() > 300);
        checkPlaces(r, c.name);
        std::map<uint32_t, At> was;
        for (size_t i = 0; i < r.crowd.people().size(); ++i) was[r.crowd.people()[i].actor_id] = drawn(r, i);
        r.run(12);
        checkPlaces(r, c.name);
        uint32_t walked = 0, kept = 0;
        for (size_t i = 0; i < r.crowd.people().size(); ++i) {
            const auto it = was.find(r.crowd.people()[i].actor_id);
            if (it == was.end()) continue;
            ++kept;
            walked += apart(it->second, drawn(r, i).data()) > 10.0;
        }
        CHECK(kept > 250);
        CHECK(walked > kept / 2);
        std::printf("[city] %-12s %4zu people, %3u within 300 ft, %3zu within 200 ft\n", c.name,
                    r.crowd.people().size(), within(r, 300), r.crowd.nearby().size());
    }
}

// No leaps and nobody out of nowhere, frame by frame: on foot, climbing, flying fast and coming down.
void testNobodyPopsOrJumps() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    Run r;
    r.at(10, 60, 0);
    r.run(6);
    CHECK(r.crowd.settled());
    struct Seen { At p; int act; };
    std::map<uint32_t, Seen> last;
    uint32_t popped = 0, vanished = 0, leapt = 0, in = 0, out = 0;
    double e = 10, n = 60, up = 0;
    uint32_t most = 0, least = 100000, landing = 0;
    for (int f = 0; f < 60 * 150; ++f) {
        const double t = f / 60.0;
        if (t < 25) {
            e += 5.0 / 60;
        } else if (t < 45) {
            up = std::min(1000.0, up + 1.0);
            e += 30.0 / 60;
        } else if (t < 70) {
            e += (t < 58 ? -160.0 : 160.0) / 60;
            n += 20.0 / 60;
        } else if (t < 90) {
            up = std::max(0.0, up - 62.0 / 60);
        }
        r.at(e, n, up);
        r.tick();
        std::map<uint32_t, Seen> cur;
        for (size_t i = 0; i < r.crowd.people().size(); ++i) cur[r.crowd.people()[i].actor_id] = { drawn(r, i), int(r.crowd.people()[i].act) };
        if (!last.empty()) {
            for (const auto& kv : cur) {
                const auto it = last.find(kv.first);
                if (it == last.end()) {
                    if (apart(kv.second.p, r.view.pos) < 1600) ++(kv.second.act == 0 ? out : popped);
                    continue;
                }
                const double d = apart(kv.second.p, it->second.p.data());
                if (d > 0.35) {
                    if (leapt < 3) std::fprintf(stderr, "  leapt %.2f ft at %.1f s (act %d)\n", d, t, kv.second.act);
                    ++leapt;
                }
            }
            for (const auto& kv : last) {
                if (cur.count(kv.first) || apart(kv.second.p, r.view.pos) >= 1600) continue;
                ++(kv.second.act == 4 ? in : vanished);
            }
        }
        last.swap(cur);
        if (t > 46 && t < 70) {
            most = std::max<uint32_t>(most, uint32_t(last.size()));
            least = std::min<uint32_t>(least, uint32_t(last.size()));
        }
        if (f == 60 * 91) landing = within(r, 300);
    }
    std::printf("[city] on foot, up to 1,000 ft and back: %u came out of doors, %u went in; aloft %u to %u people; "
                "within 300 ft on landing %u, a minute later %u\n", out, in, least, most, landing, within(r, 300));
    CHECK(popped == 0);
    CHECK(vanished == 0);
    CHECK(leapt == 0);
    CHECK(out > 50 && in > 50);
    CHECK(least > 300);
    CHECK(within(r, 300) > 60);
    checkPlaces(r, "after the flight");
}

void testNight() {
    using N = npc::NightCrowd;
    for (float h : { 9.0f, 13.0f, 18.0f }) CHECK(npc::LiveCrowd::shareAt(h, false, N::Normal) == 1.0f);
    for (float h : { 23.5f, 0.5f, 2.0f, 4.9f }) {
        CHECK(std::fabs(npc::LiveCrowd::shareAt(h, true, N::Low) - 1.0f / 6) < 0.01f);
        CHECK(std::fabs(npc::LiveCrowd::shareAt(h, true, N::Normal) - 1.0f / 3) < 0.01f);
        CHECK(std::fabs(npc::LiveCrowd::shareAt(h, true, N::High) - 2.0f / 3) < 0.01f);
    }
    CHECK(npc::LiveCrowd::shareAt(3.0f, true, N::Off) == 0.0f);
    CHECK(npc::LiveCrowd::shareAt(23.5f, true, N::Off) > 0.05f);

    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    Run r;
    r.at(10, 60, 0);
    r.clock.hour_24 = 12.0f;
    r.run(60, 0.05);
    const double day = double(r.crowd.people().size());
    r.clock.hour_24 = 3.0f;
    r.clock.is_night = true;
    struct Want { N night; double low, high; };
    for (const Want& w : { Want{ N::Normal, 0.26, 0.42 }, Want{ N::High, 0.55, 0.78 }, Want{ N::Low, 0.11, 0.24 },
                           Want{ N::Off, 0.0, 0.03 }, Want{ N::Normal, 0.26, 0.42 } }) {
        r.setup.night = w.night;
        // At once: people begin to go home or come out, but nobody is taken out of sight.
        const int before = int(r.crowd.people().size());
        r.tick();
        CHECK(std::abs(int(r.crowd.people().size()) - before) < 8);
        r.run(240, 0.05);
        const double share = double(r.crowd.people().size()) / day;
        std::printf("[city] night crowd %d: %4zu of %.0f outdoors, %.2f\n", int(w.night), r.crowd.people().size(), day, share);
        CHECK(share >= w.low && share <= w.high);
    }
    checkPlaces(r, "night");
}

void testWeatherAndAir() {
    auto danger = [](uint32_t wx, uint32_t hz) {
        OsmCityInfo c = {};
        c.wx_condition = wx;
        c.hazard_kind = hz;
        return npc::LiveCrowd::isDanger(c);
    };
    for (uint32_t wx : { 0u, 1u, 2u, 6u, 9u }) CHECK(!danger(wx, 0));
    for (uint32_t wx : { 3u, 4u, 5u, 7u, 8u }) CHECK(danger(wx, 0));
    for (uint32_t hz : { 1u, 2u, 3u }) CHECK(danger(0, hz));

    for (bool ring : { true, false }) {
        for (uint32_t air : { 1u, 0u }) {
            if (ring) g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
            else g.reset({ 1, 20997, 0.3, 0.3, 0, 0 });
            g.bigCity();
            g.city.has_air = air;
            Run r;
            r.at(10, 60, 0);
            r.run(6);
            uint32_t suits = 0;
            for (const auto& p : r.crowd.people()) suits += p.outfit == OSM_OUTFIT_VACSUIT;
            // On a ringworld nobody needs a suit, whatever the city says; on an airless planet everybody does.
            CHECK(suits == ((!ring && !air) ? r.crowd.people().size() : 0u));
        }
    }

    g.city.has_air = 1;
    Run r;
    r.at(10, 60, 0);
    r.run(6);
    const size_t before = r.crowd.people().size();
    g.city.wx_condition = 3;
    r.tick();
    CHECK(r.crowd.people().size() == before);
    r.run(90, 0.05);
    CHECK(r.crowd.people().size() < before / 10);
    g.city.wx_condition = 0;
    r.run(90, 0.05);
    CHECK(r.crowd.people().size() > before / 2);

    // Dome enclosures on an airless globe: buildings with enclosure_id != 0 and world_frame.in_enclosure
    // grant breathable air outdoors (no vacsuits).
    g.reset({ 1, 20997, 0.3, 0.3, 0, 0 });
    g.bigCity();
    g.city.has_air = 0;
    for (auto& b : g.buildings) b.enclosure_id = 42u;
    Run enclosed_bld;
    enclosed_bld.at(10, 60, 0);
    enclosed_bld.run(6);
    CHECK(!enclosed_bld.crowd.people().empty());
    uint32_t enclosed_suits = 0;
    for (const auto& p : enclosed_bld.crowd.people()) enclosed_suits += p.outfit == OSM_OUTFIT_VACSUIT;
    CHECK(enclosed_suits == 0u);

    // Same dome-enclosed city under tight work budget so the 4 s arrival timeout fires before doors finish grounding.
    g.reset({ 1, 20997, 0.3, 0.3, 0, 0 });
    g.bigCity();
    g.city.has_air = 0;
    for (auto& b : g.buildings) b.enclosure_id = 42u;
    Run enclosed_slow;
    enclosed_slow.crowd.limitWork(400u);
    enclosed_slow.at(10, 60, 0);
    enclosed_slow.run(12);
    CHECK(!enclosed_slow.crowd.people().empty());
    uint32_t slow_suits = 0;
    for (const auto& p : enclosed_slow.crowd.people()) slow_suits += p.outfit == OSM_OUTFIT_VACSUIT;
    CHECK(slow_suits == 0u);

    g.reset({ 1, 20997, 0.3, 0.3, 0, 0 });
    g.bigCity();
    g.city.has_air = 0;
    Run enclosed_frame;
    enclosed_frame.setup.in_enclosure = true;
    enclosed_frame.at(10, 60, 0);
    enclosed_frame.run(6);
    CHECK(!enclosed_frame.crowd.people().empty());
    uint32_t frame_suits = 0;
    for (const auto& p : enclosed_frame.crowd.people()) frame_suits += p.outfit == OSM_OUTFIT_VACSUIT;
    CHECK(frame_suits == 0u);
}

void testSizes() {
    OsmCityInfo c = {};
    uint32_t last = 0, step = 1000000;
    for (uint32_t res : { 5u, 50u, 500u, 5000u, 50000u }) {
        c.residents = res;
        const uint32_t n = npc::LiveCrowd::outdoorsByDay(c, 0, 0, npc::Density::High);
        CHECK(n > last);
        const uint32_t factor = last ? n * 100u / last : 100000u;
        CHECK(factor <= step);
        step = factor;
        last = n;
    }
    c.residents = 32000;
    auto n = [&](npc::Density d) { return npc::LiveCrowd::outdoorsByDay(c, 190, 0, d); };
    std::printf("[city] 32,000 residents: %u outdoors by day at Low, %u Medium, %u High, %u Crowded\n",
                n(npc::Density::Low), n(npc::Density::Medium), n(npc::Density::High), n(npc::Density::Crowded));

    // An outpost: two sheds on a moon, no roads.
    g.reset({ 1, 5000, 0.2, 0.1, 0, 0 });
    g.city.settlement_kind = OSM_SETTLEMENT_OUTPOST;
    g.city.residents = 4;
    g.add(52, 0, 0, g.ground(0, 0), 0, 12, 12, 20);
    g.add(20, 90, 20, g.ground(90, 20), 0.5, 12, 12, 20);
    Run r;
    r.at(30, -40, 0);
    r.run(30);
    CHECK(r.crowd.people().size() >= 2 && r.crowd.people().size() < 20);
    checkPlaces(r, "outpost");

    // Nothing at all: nobody, and no harm.
    g.reset({ 1, 5000, 0.2, 0.1, 0, 0 });
    Run none;
    none.at(0, 0, 0);
    none.run(8);
    CHECK(none.crowd.people().empty());
}

void testDecksWaterAndBuildingsThatChange() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    g.lake_e = -300;
    g.lake_n = 200;
    g.lake_r = 60;
    Run r;
    const double de = 700, dn = 500;
    r.at(de, dn, 180);
    r.run(40);
    uint32_t deck = 0, empty_deck = 0, wet = 0;
    for (const auto& p : r.crowd.people()) {
        double e, n;
        g.w.flat(p.pos, e, n);
        const double alt = g.w.altitude(p.pos);
        deck += std::fabs(e - de) < 82 && std::fabs(n - dn) < 82 && std::fabs(alt - g.decks[1].alt) < 2;
        empty_deck += std::fabs(e + 700) < 92 && std::fabs(n + 300) < 92 && std::fabs(alt - g.decks[0].alt) < 2;
        wet += std::hypot(e - g.lake_e, n - g.lake_n) < g.lake_r - 26;
    }
    CHECK(deck > 3);
    CHECK(empty_deck > 0);
    CHECK(wet == 0);
    checkPlaces(r, "on a platform");

    // Designs arrive over time and buildings come and go: people stay who and where they are.
    for (size_t round = 0; round < 6; ++round) {
        std::map<uint32_t, At> was;
        for (size_t i = 0; i < r.crowd.people().size(); ++i) was[r.crowd.people()[i].actor_id] = drawn(r, i);
        g.buildings[round * 9 + 5].design_loaded ^= 1u;
        g.buildings[round * 9 + 6].entrance_count ^= 1u;
        const uint32_t before = r.crowd.net().generation();
        uint32_t leapt = 0;
        for (int f = 0; f < 100; ++f) {
            r.tick();
            for (size_t i = 0; i < r.crowd.people().size(); ++i) {
                const auto it = was.find(r.crowd.people()[i].actor_id);
                if (it == was.end()) continue;
                const At now = drawn(r, i);
                leapt += apart(now, it->second.data()) > 0.35;
                it->second = now;
            }
        }
        CHECK(leapt == 0);
        CHECK(r.crowd.net().generation() > before);
    }
}

void testTalkAndDoors() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    Run r;
    r.at(100, 40, 1); // by the square
    r.run(40);
    uint32_t talking = 0;
    for (const auto& p : r.crowd.people()) talking += p.state == npc::NpcState::TalkGesture;
    CHECK(talking > 3);
    // Nobody stands in a block: people near the player keep their distance.
    uint32_t pairs = 0;
    const std::vector<uint32_t> near = r.crowd.nearby();
    CHECK(near.size() > 20);
    for (size_t a = 0; a < near.size(); ++a) {
        for (size_t b = a + 1; b < near.size(); ++b) pairs += apart(drawn(r, near[a]), drawn(r, near[b]).data()) < 1.2;
    }
    if (pairs > near.size() / 12) std::fprintf(stderr, "  %u pairs too close of %zu people\n", pairs, near.size());
    CHECK(pairs <= near.size() / 12);

    // Somebody spoken to stops, and walks on afterwards.
    uint32_t who = 0;
    for (uint32_t i : near) {
        if (r.crowd.people()[i].moving && !r.crowd.people()[i].going_in) who = r.crowd.people()[i].actor_id;
    }
    CHECK(who != 0);
    r.crowd.setDialogueActor(who);
    r.run(1);
    float p0[3];
    std::memcpy(p0, r.crowd.findActor(who)->pos, sizeof(p0));
    r.run(3);
    CHECK(std::memcmp(p0, r.crowd.findActor(who)->pos, sizeof(p0)) == 0);
    r.crowd.setDialogueActor(0);
    r.run(4);
    CHECK(r.crowd.findActor(who) == nullptr || std::memcmp(p0, r.crowd.findActor(who)->pos, sizeof(p0)) != 0);

    npc::ActorRoutineSnapshot snap;
    CHECK(r.crowd.routineOf(r.crowd.people()[0].actor_id, snap));
    CHECK(!snap.activity_label.empty() && !snap.home_label.empty());

    const OsmBuilding b = r.crowd.nearestDoorBuilding(r.view.pos, 400.0f);
    CHECK(b != 0);
    const size_t n = r.crowd.people().size();
    r.crowd.sendOut(b);
    CHECK(r.crowd.people().size() == n + 1);
}

void testMultiSpeciesCityDistribution() {
    g_requested_species.clear();
    g_species_archetypes.clear();
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    std::strcpy(g.city.resident_species, "SpeciesA=60;SpeciesB=40");

    Run r;
    r.setup.archetype = &recordingArchetypeOf;
    r.crowd.forceOutdoorsByDay(400u);
    r.at(10, 60, 0);
    r.run(8);

    CHECK(!r.crowd.people().empty());
    CHECK(!g_requested_species.empty());

    uint32_t arch_a = 0u, arch_b = 0u, arch_raw = 0u;
    for (const std::string& sp : g_requested_species) {
        if (sp == "SpeciesA") ++arch_a;
        else if (sp == "SpeciesB") ++arch_b;
        else if (sp.find(';') != std::string::npos || sp.find('=') != std::string::npos) ++arch_raw;
    }
    CHECK(arch_raw == 0u);
    CHECK(arch_a > 0u);
    CHECK(arch_b > 0u);

    uint32_t people_a = 0u, people_b = 0u;
    for (size_t i = 0; i < r.crowd.people().size(); ++i) {
        const auto& p = r.crowd.people()[i];
        const auto& inst = r.crowd.instances()[i];
        CHECK(p.species == "SpeciesA" || p.species == "SpeciesB");
        CHECK(inst.archetype == g_species_archetypes[std::make_pair(p.species, p.outfit)]);
        if (p.species == "SpeciesA") ++people_a;
        else if (p.species == "SpeciesB") ++people_b;
    }
    const double total = static_cast<double>(people_a + people_b);
    const double frac_a = (total > 0.0) ? static_cast<double>(people_a) / total : 0.0;
    std::printf("[city] multi-species 60/40: %u SpeciesA (%.1f%%), %u SpeciesB (%.1f%%), %zu archetype requests\n",
                people_a, frac_a * 100.0, people_b, (1.0 - frac_a) * 100.0, g_requested_species.size());
    CHECK(total >= 150.0);
    CHECK(frac_a >= 0.48 && frac_a <= 0.72);
    CHECK(g_species_archetypes.size() <= 16u);
}

// What a tick costs. The game's own ground lookup isn't in it.
void testCost() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    for (uint32_t n : { 250u, 1000u }) {
        for (double up : { 0.0, 1000.0 }) {
            Run r;
            r.crowd.forceOutdoorsByDay(n);
            double e = 10;
            r.at(e, 60, up);
            r.run(12);
            std::vector<double> ms;
            for (int f = 0; f < 1200; ++f) {
                e = std::min(900.0, e + (up > 0 ? 80.0 : 5.0) / 60);
                r.at(e, 60, up);
                const auto t0 = std::chrono::steady_clock::now();
                r.tick();
                ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            }
            std::sort(ms.begin(), ms.end());
            double sum = 0;
            for (double m : ms) sum += m;
            std::printf("[perf] %4u wanted, %4.0f ft up: %4zu people (%3zu near), %.3f ms a tick, 99 of 100 under %.3f, worst %.3f\n",
                        n, up, r.crowd.people().size(), r.crowd.nearby().size(), sum / double(ms.size()), ms[ms.size() * 99 / 100], ms.back());
            CHECK(sum / double(ms.size()) < 0.25);
        }
    }
}

void testFrontageGatesSocialGroupsAndAntiSwarm() {
    // 1. Populated Ground Platform vs Empty Dirt (AEC Walled City-style fixture).
    {
        g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
        g.base = 40.0;
        g.hill = 0.0;
        g.city.residents = 8000;
        constexpr uint32_t kPlatId = 777u;
        constexpr double kPlatAlt = 40.0;
        constexpr double kPlatHalf = 600.0;

        // Ground Platform: 1200x1200 ft, 33-ft perimeter battlements, site_max[2] = 0, 4 perimeter gates at z = 0.1.
        const uint32_t plat_h = g.add(37, 0, 0, kPlatAlt, 0.0, kPlatHalf, kPlatHalf, 33.0, kPlatId, false);
        (void)plat_h;
        {
            OsmBuildingInfo& pb = g.buildings.back();
            pb.hull_min[0] = -600.0f; pb.hull_min[1] = -600.0f; pb.hull_min[2] = 0.0f;
            pb.hull_max[0] =  600.0f; pb.hull_max[1] =  600.0f; pb.hull_max[2] = 33.0f;
            pb.site_min[0] = -640.0f; pb.site_min[1] = -640.0f; pb.site_min[2] = -5.0f;
            pb.site_max[0] =  640.0f; pb.site_max[1] =  640.0f; pb.site_max[2] = 0.0f;
            pb.entrance_count = 4u;
            g.w.place( 600.0,    0.0, kPlatAlt + 0.1, pb.entrances[0]);
            g.w.place(-600.0,    0.0, kPlatAlt + 0.1, pb.entrances[1]);
            g.w.place(   0.0,  600.0, kPlatAlt + 0.1, pb.entrances[2]);
            g.w.place(   0.0, -600.0, kPlatAlt + 0.1, pb.entrances[3]);
        }
        g.decks.push_back({ kPlatId, 0.0, 0.0, kPlatHalf, kPlatAlt });

        // Custom surface sampler: 33-ft battlements along perimeter walls except 4 gate openings,
        // flat 40-ft platform deck inside (plus an elevated 8.2-ft stair landing at bld_a's apron),
        // and 40-ft terrain outside.
        g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
            (void)ref;
            mock::City* c = mock::City::of(s);
            ++c->samples;
            double e = 0.0, n = 0.0;
            c->w.flat(at, e, n);
            out->size = sizeof(*out);
            out->has_surface = 1u;
            out->sea_depth_ft = 0.0f;
            if (std::fabs(e - (-220.0)) <= 2.5 && std::fabs(n - (-186.0)) <= 0.6) {
                // Elevated-stair landing mesh at bld_a's apron (non-platform surface at kPlatAlt + 8.2 ft).
                const double alt = 40.0 + 8.2;
                out->surface_kind = OSM_SURFACE_TERRAIN;
                out->platform_id = 0u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            } else if (std::fabs(e) <= 600.0 && std::fabs(n) <= 600.0) {
                const bool east_west_gate = std::fabs(e) >= 578.0 && std::fabs(n) <= 24.0;
                const bool north_south_gate = std::fabs(n) >= 578.0 && std::fabs(e) <= 24.0;
                const bool on_parapet = (std::fabs(e) >= 580.0 || std::fabs(n) >= 580.0) && !east_west_gate && !north_south_gate;
                const double alt = on_parapet ? (40.0 + 33.0) : 40.0;
                out->surface_kind = OSM_SURFACE_PLATFORM;
                out->platform_id = 777u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            } else {
                const double alt = c->ground(e, n);
                out->surface_kind = OSM_SURFACE_TERRAIN;
                out->platform_id = 0u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            }
            return 1u;
        };

        // Place a 28-ft wall-top turret FIRST on the platform so naive first-building deckZ would be hijacked.
        const uint32_t turret_h = g.add(120, -560, -560, kPlatAlt + 28.0, 0.0, 12.0, 12.0, 20.0, kPlatId, false);
        (void)turret_h;
        {
            OsmBuildingInfo& tb = g.buildings.back();
            tb.site_min[2] = -2.0f; tb.site_max[2] = 0.0f;
        }

        // Helper to add a real-style .SoH building with buried foundation skirt (hull_min[2] = -120),
        // flat site_max[2] = 0, and optional elevated stair entrance on local +Y at z = 8.2 ft.
        auto addSohBuilding = [&](uint32_t ind, double e, double n, double turn, double hx, double hy, double hz,
                                  bool has_stair_door) -> uint32_t {
            const uint32_t h = g.add(ind, e, n, kPlatAlt, turn, hx, hy, hz, kPlatId, false);
            OsmBuildingInfo& b = g.buildings.back();
            b.hull_min[2] = -120.0f;
            b.site_min[0] = static_cast<float>(-hx); b.site_min[1] = static_cast<float>(-hy); b.site_min[2] = -5.0f;
            b.site_max[0] = static_cast<float>( hx); b.site_max[1] = static_cast<float>( hy); b.site_max[2] = 0.0f;
            if (has_stair_door) {
                b.entrance_count = 1u;
                const float loc[3] = { 0.0f, static_cast<float>(hy), 8.2f };
                npc::StreetNet::toWorld(b.transform, loc, b.entrances[0]);
            } else {
                b.entrance_count = 0u;
            }
            return h;
        };

        const uint32_t bld_a = addSohBuilding(105, -220.0, -220.0, 0.0, 35.0, 30.0, 55.0, true);
        const uint32_t bld_b = addSohBuilding(104,  220.0, -220.0, 0.0, 35.0, 30.0, 55.0, true);
        const uint32_t bld_c = addSohBuilding(20,     0.0, -220.0, 0.0, 35.0, 30.0, 50.0, false); // +Y fallback
        addSohBuilding(22, -220.0,  240.0, mock::kPi, 35.0, 30.0, 55.0, true);
        addSohBuilding(75,  120.0,  240.0, mock::kPi, 35.0, 30.0, 55.0, true);
        addSohBuilding(103, -380.0,  130.0, mock::kPi, 30.0, 30.0, 50.0, true);
        addSohBuilding(102,  380.0,  130.0, mock::kPi, 30.0, 30.0, 50.0, true);
        // Perimeter building inside the walled platform near the North battlement, 70 ft inside an outside road.
        const uint32_t bld_perim = addSohBuilding(102, 340.0, 540.0, 0.0, 25.0, 25.0, 50.0, true);

        // Central 3-ft-tall flat landing pad (non-solid: hull_max[2] - ground_z == 3.0 <= 4.5).
        const uint32_t pad_h = g.add(52, -90.0, 60.0, kPlatAlt, 0.0, 60.0, 60.0, 3.0, kPlatId, false);
        {
            OsmBuildingInfo& pb = g.buildings.back();
            pb.hull_min[2] = -20.0f; pb.hull_max[2] = 3.0f;
            pb.site_min[2] = -2.0f;  pb.site_max[2] = 0.0f;
            g.boxes.back().solid = false;
        }

        // Park with small central ornament hull (+-14) and wide walkable plaza site (+-67.5).
        const uint32_t park_h = g.add(114, 120.0, 80.0, kPlatAlt, 0.0, 14.0, 14.0, 12.0, kPlatId, false);
        (void)park_h;
        {
            OsmBuildingInfo& pk = g.buildings.back();
            pk.hull_min[0] = -14.0f; pk.hull_min[1] = -14.0f; pk.hull_min[2] = 0.0f;
            pk.hull_max[0] =  14.0f; pk.hull_max[1] =  14.0f; pk.hull_max[2] = 12.0f;
            pk.site_min[0] = -67.5f; pk.site_min[1] = -67.5f; pk.site_min[2] = -2.0f;
            pk.site_max[0] =  67.5f; pk.site_max[1] =  67.5f; pk.site_max[2] = 0.0f;
        }

        // Outside game road passing right by the East gate (NO internal game roads on the platform),
        // plus an outside road 70 ft past the North battlement beside bld_perim.
        g.road(640.0, -300.0, 640.0, 300.0, 24.0f);
        g.road(200.0, 670.0, 500.0, 670.0, 24.0f);

        Run r;
        r.crowd.forceOutdoorsByDay(200u);
        r.at(0, 0, 2);
        r.run(14);
        CHECK(r.crowd.settled());
        CHECK(!r.crowd.people().empty());

        const npc::StreetNet& net = r.crowd.net();
        const auto& vs = net.vertices();
        const auto& ls = net.links();

        // Elevated z = 8.2 ft doors push aprons out to the ground foot of the ramp and record threshold at kPlatAlt + 8.2.
        uint32_t apron_a = npc::StreetNet::kNone, apron_b = npc::StreetNet::kNone, apron_c = npc::StreetNet::kNone;
        uint32_t apron_perim = npc::StreetNet::kNone;
        const npc::StreetNet::Door* door_a = nullptr;
        for (const auto& dr : net.doors()) {
            if (dr.building == bld_a) { apron_a = dr.apron; door_a = &dr; }
            if (dr.building == bld_b) apron_b = dr.apron;
            if (dr.building == bld_c) apron_c = dr.apron;
            if (dr.building == bld_perim) apron_perim = dr.apron;
        }
        CHECK(apron_a != npc::StreetNet::kNone && vs[apron_a].ground == npc::StreetNet::Ground::Good);
        CHECK(door_a != nullptr && door_a->has_threshold &&
              std::fabs(g.w.altitude(door_a->threshold) - (kPlatAlt + 8.2)) < 0.25);
        CHECK(apron_b != npc::StreetNet::kNone && vs[apron_b].ground == npc::StreetNet::Ground::Good);
        CHECK(apron_c != npc::StreetNet::kNone && vs[apron_c].ground == npc::StreetNet::Ground::Good);
        CHECK(apron_perim != npc::StreetNet::kNone && vs[apron_perim].ground == npc::StreetNet::Ground::Good);

        // +Y front fallback for bld_c (entrance_count == 0 at (0, -220), hy = 30 -> apron on +Y side n > -195).
        if (apron_c != npc::StreetNet::kNone) {
            double ec = 0.0, nc = 0.0;
            g.w.flat(vs[apron_c].p, ec, nc);
            CHECK(nc > -195.0);
        }

        // Frontage vertices exist on +Y faces, gate portals ground as Good, no parapet samples accepted,
        // park plaza spans site (> 50 ft from center), and deckZ stays near 40 ft (not hijacked to 68 ft).
        uint32_t frontage_good = 0u, gate_good = 0u, parapet_bad = 0u, bld_c_frontage = 0u;
        double max_park_dist = 0.0;
        for (const auto& v : vs) {
            if (v.ground != npc::StreetNet::Ground::Good) continue;
            if (v.place == npc::StreetNet::Place::Frontage) {
                ++frontage_good;
                double ve = 0.0, vn = 0.0;
                g.w.flat(v.p, ve, vn);
                if (std::fabs(ve) <= 45.0 && vn > -195.0 && vn < -170.0) ++bld_c_frontage;
            }
            if (v.is_gate) ++gate_good;
            if (v.place == npc::StreetNet::Place::Path ||
                v.place == npc::StreetNet::Place::Frontage ||
                v.place == npc::StreetNet::Place::Deck) {
                if (v.alt > static_cast<float>(kPlatAlt) + 12.0f) ++parapet_bad;
            }
            if (v.place == npc::StreetNet::Place::Plaza) {
                double ve = 0.0, vn = 0.0;
                g.w.flat(v.p, ve, vn);
                const double d = std::hypot(ve - 120.0, vn - 80.0);
                if (d < 120.0 && d > max_park_dist) max_park_dist = d;
            }
        }
        CHECK(frontage_good > 6u);
        CHECK(bld_c_frontage > 0u);
        CHECK(gate_good >= 4u);
        CHECK(parapet_bad == 0u);
        CHECK(max_park_dist > 50.0);

        const npc::StreetNet::Block* plat_blk = nullptr;
        for (const auto& blk : net.blocks()) {
            if (blk.deck && blk.info.platform_id == kPlatId) plat_blk = &blk;
        }
        CHECK(plat_blk != nullptr && plat_blk->has_deck_alt && std::fabs(plat_blk->deck_alt - static_cast<float>(kPlatAlt)) < 3.0f);

        const npc::StreetNet::Block* pad_blk = net.findBlock(pad_h);
        CHECK(pad_blk != nullptr && !pad_blk->solid);

        // Buildings on the platform connect directly to each other WITHOUT needing Deck grid,
        // connect out through a platform gate portal to the outside terrain road,
        // and NEVER link directly across the 33-ft battlement outside a gate.
        auto reachable = [&](uint32_t start, bool allow_deck, uint32_t target_v, bool want_outside_road,
                             bool allow_gates = true) -> bool {
            if (start == npc::StreetNet::kNone || start >= vs.size()) return false;
            std::vector<uint8_t> seen(vs.size(), 0u);
            std::vector<uint32_t> q;
            seen[start] = 1u;
            q.push_back(start);
            for (size_t qi = 0; qi < q.size(); ++qi) {
                const uint32_t cur = q[qi];
                if (target_v != npc::StreetNet::kNone && cur == target_v) return true;
                if (want_outside_road && vs[cur].place == npc::StreetNet::Place::Road) {
                    double ve = 0.0, vn = 0.0;
                    g.w.flat(vs[cur].p, ve, vn);
                    if (std::fabs(ve) > 605.0 || std::fabs(vn) > 605.0) return true;
                }
                const auto& cv = vs[cur];
                for (uint32_t li = cv.first; li < cv.first + cv.count; ++li) {
                    const uint32_t nxt = ls[li].to;
                    if (seen[nxt] || !net.usable(cur, ls[li])) continue;
                    if (!allow_deck && vs[nxt].place == npc::StreetNet::Place::Deck) continue;
                    if (!allow_gates && vs[nxt].is_gate) continue;
                    seen[nxt] = 1u;
                    q.push_back(nxt);
                }
            }
            return false;
        };
        CHECK(reachable(apron_a, false, apron_b, false));
        CHECK(reachable(apron_a, true, npc::StreetNet::kNone, true));
        CHECK(!reachable(apron_perim, true, npc::StreetNet::kNone, true, false));
        uint32_t wall_crossing_links = 0u;
        for (uint32_t vi = 0; vi < vs.size(); ++vi) {
            if (vs[vi].is_gate || vs[vi].ground != npc::StreetNet::Ground::Good) continue;
            double ae = 0.0, an = 0.0;
            g.w.flat(vs[vi].p, ae, an);
            const bool a_in = std::fabs(ae) < 595.0 && std::fabs(an) < 595.0;
            for (uint32_t li = vs[vi].first; li < vs[vi].first + vs[vi].count; ++li) {
                const uint32_t wi = ls[li].to;
                if (wi <= vi || vs[wi].is_gate || !net.usable(vi, ls[li])) continue;
                double be = 0.0, bn = 0.0;
                g.w.flat(vs[wi].p, be, bn);
                const bool b_out = std::fabs(be) > 605.0 || std::fabs(bn) > 605.0;
                const bool b_in = std::fabs(be) < 595.0 && std::fabs(bn) < 595.0;
                const bool a_out = std::fabs(ae) > 605.0 || std::fabs(an) > 605.0;
                if ((a_in && b_out) || (a_out && b_in)) ++wall_crossing_links;
            }
        }
        CHECK(wall_crossing_links == 0u);

        // Majority of spawned NPCs stand/walk on frontages, plazas, desire-paths, and roads rather than bare Deck dirt.
        uint32_t total_resolved = 0u, deck_only = 0u;
        uint32_t neg_lane = 0u, pos_lane = 0u;
        for (const auto& p : r.crowd.people()) {
            if (p.generation == net.generation() && p.from < vs.size() && p.to < vs.size()) {
                ++total_resolved;
                if (vs[p.from].place == npc::StreetNet::Place::Deck &&
                    vs[p.to].place == npc::StreetNet::Place::Deck) {
                    ++deck_only;
                }
            }
            if (!p.on_road && p.act == npc::LiveCrowd::Person::Act::Street) {
                if (p.lane < -0.1f) ++neg_lane;
                if (p.lane >  0.1f) ++pos_lane;
            }
        }
        const double deck_only_ratio = total_resolved ? (static_cast<double>(deck_only) / static_cast<double>(total_resolved)) : 1.0;
        std::printf("[city] walled platform: %u frontage, %u gates, max_park=%.1f ft, deck_only=%.2f (%u/%u), off-road lanes -%u/+%u\n",
                    frontage_good, gate_good, max_park_dist, deck_only_ratio, deck_only, total_resolved, neg_lane, pos_lane);
        CHECK(total_resolved > 40u);
        CHECK(deck_only_ratio < 0.25);
        // 4a. Two-sided off-road spread: walkers use both negative and positive lateral offsets.
        CHECK(neg_lane > 5u && pos_lane > 5u);
    }

    // 2. Anti-dogpile gather spacing + 3. 2-3 person walking social groups & graceful breakup
    //    + 4b. Multi-route going_in on bigCity().
    {
        g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
        g.bigCity();
        Run r;
        r.at(10, 60, 0);
        r.run(10);
        CHECK(r.crowd.settled());

        // 2. Anti-dogpile gather spacing: every pair of distinct gather centers is >= 17.5 ft apart.
        const npc::StreetNet& net = r.crowd.net();
        const npc::WorldShape sh = r.shape();
        std::vector<At> gcenters;
        for (uint32_t vi = 0; vi < net.vertices().size(); ++vi) {
            if (net.vertices()[vi].ground != npc::StreetNet::Ground::Good || net.vertices()[vi].gather == 0xFFu) continue;
            float c[3];
            if (net.gatherCenter(sh, vi, c)) gcenters.push_back({ c[0], c[1], c[2] });
        }
        CHECK(gcenters.size() > 10u);
        uint32_t gather_too_close = 0u;
        for (size_t a = 0; a < gcenters.size(); ++a) {
            for (size_t b = a + 1; b < gcenters.size(); ++b) {
                if (apart(gcenters[a], gcenters[b].data()) < 17.5) ++gather_too_close;
            }
        }
        CHECK(gather_too_close == 0u);

        // 3. 2-3 person walking social groups & smooth step bounds over 120 seconds.
        std::map<uint32_t, At> last;
        uint32_t leapt = 0u;
        uint32_t max_walkers = 0u, max_companions = 0u;
        bool saw_trio = false;
        for (int f = 0; f < 60 * 60; ++f) {
            r.tick(1.0 / 60.0);
            std::map<uint32_t, At> cur;
            uint32_t walkers = 0u, companions = 0u;
            std::map<uint32_t, uint32_t> leader_counts;
            for (size_t i = 0; i < r.crowd.people().size(); ++i) {
                const auto& p = r.crowd.people()[i];
                const At pt = drawn(r, i);
                cur[p.actor_id] = pt;
                if (p.act == npc::LiveCrowd::Person::Act::Street && p.moving) {
                    ++walkers;
                    if (p.group_leader != 0u) {
                        ++companions;
                        if (++leader_counts[p.group_leader] >= 2u) saw_trio = true;
                    }
                }
                const auto it = last.find(p.actor_id);
                if (it != last.end()) {
                    const double step = apart(pt, it->second.data());
                    if (step > 0.35) {
                        if (leapt < 3u) std::fprintf(stderr, "  social-group leapt %.2f ft at f=%d (act %d)\n", step, f, int(p.act));
                        ++leapt;
                    }
                }
            }
            if (companions > max_companions) {
                max_companions = companions;
                max_walkers = walkers;
            }
            last.swap(cur);
        }
        std::printf("[city] social groups: peak %u companions of %u walkers (%.1f%%), trio=%d, leapt=%u\n",
                    max_companions, max_walkers,
                    max_walkers ? 100.0 * double(max_companions) / double(max_walkers) : 0.0,
                    int(saw_trio), leapt);
        CHECK(max_walkers > 50u);
        CHECK(max_companions * 10u > max_walkers); // > 10% of walkers
        CHECK(saw_trio);
        CHECK(leapt == 0u);

        // 3b. Dialogue pause on a group leader -> companion detaches cleanly without stalling or jumping.
        uint32_t dlg_leader = 0u, dlg_comp = 0u;
        for (uint32_t idx : r.crowd.nearby()) {
            const auto& p = r.crowd.people()[idx];
            if (p.group_leader != 0u && p.moving && r.crowd.findActor(p.group_leader) != nullptr) {
                dlg_leader = p.group_leader;
                dlg_comp = p.actor_id;
                break;
            }
        }
        if (dlg_leader == 0u) {
            for (const auto& p : r.crowd.people()) {
                if (p.group_leader != 0u && p.moving && r.crowd.findActor(p.group_leader) != nullptr) {
                    dlg_leader = p.group_leader;
                    dlg_comp = p.actor_id;
                    break;
                }
            }
        }
        CHECK(dlg_leader != 0u && dlg_comp != 0u);
        if (dlg_leader != 0u) {
            // Move viewer next to the leader (within 10 ft) only if leader wasn't already near.
            const auto* lp = r.crowd.findActor(dlg_leader);
            if (lp && apart({ r.view.pos[0], r.view.pos[1], r.view.pos[2] }, lp->pos) > 180.0) {
                double le = 0.0, ln = 0.0;
                g.w.flat(lp->pos, le, ln);
                r.at(le + 6.0, ln, 0.0);
                r.tick(1.0 / 60.0);
                last.clear();
            }
            r.crowd.setDialogueActor(dlg_leader);
            bool detached = false;
            At comp_start = { 0.0f, 0.0f, 0.0f };
            bool has_start = false;
            double comp_moved = 0.0;
            for (int f = 0; f < 60 * 15; ++f) {
                r.tick(1.0 / 60.0);
                std::map<uint32_t, At> cur;
                for (size_t i = 0; i < r.crowd.people().size(); ++i) {
                    const auto& p = r.crowd.people()[i];
                    const At pt = drawn(r, i);
                    cur[p.actor_id] = pt;
                    const auto it = last.find(p.actor_id);
                    if (it != last.end() && apart(pt, it->second.data()) > 0.35) ++leapt;
                }
                last.swap(cur);
                const auto* cp = r.crowd.findActor(dlg_comp);
                if (!cp) {
                    detached = true;
                    break;
                }
                if (cp->group_leader == 0u) detached = true;
                if (detached) {
                    if (!has_start) {
                        comp_start = { cp->pos[0], cp->pos[1], cp->pos[2] };
                        has_start = true;
                    } else {
                        comp_moved = std::max(comp_moved, apart(comp_start, cp->pos));
                    }
                }
            }
            r.crowd.setDialogueActor(0u);
            CHECK(detached);
            CHECK(!has_start || comp_moved > 2.0);
            CHECK(leapt == 0u);
        }

        // 3c & 4b. Night transition (without danger hazard): leaders walk to doors and enter buildings
        //          (companions detach cleanly without jumps) AND going_in crowds use parallel routes
        //          rather than collapsing onto a single deterministic to_door tree edge.
        r.clock.hour_24 = 3.0f;
        r.clock.is_night = true;
        r.setup.night = npc::NightCrowd::Off;

        std::map<uint32_t, uint32_t> tracked_comp_to_ldr;
        std::map<uint32_t, int> leader_gone_frame;
        for (const auto& p : r.crowd.people()) {
            if (p.group_leader != 0u) tracked_comp_to_ldr[p.actor_id] = p.group_leader;
        }
        std::map<uint32_t, uint32_t> prev_to;
        uint32_t alt_going_in_hops = 0u, total_going_in_hops = 0u;
        uint32_t entry_detach_ok = 0u, entry_detach_fail = 0u;
        for (int f = 0; f < 60 * 60; ++f) {
            r.tick(1.0 / 60.0);
            const npc::StreetNet& cnet = r.crowd.net();
            const auto& cvs = cnet.vertices();
            std::map<uint32_t, At> cur;
            for (size_t i = 0; i < r.crowd.people().size(); ++i) {
                const auto& p = r.crowd.people()[i];
                const At pt = drawn(r, i);
                cur[p.actor_id] = pt;
                const auto it = last.find(p.actor_id);
                if (it != last.end() && apart(pt, it->second.data()) > 0.35) ++leapt;

                if (p.going_in && p.act == npc::LiveCrowd::Person::Act::Street &&
                    p.generation == cnet.generation() && p.from < cvs.size() && p.to < cvs.size() && p.from != p.to) {
                    const auto pit = prev_to.find(p.actor_id);
                    if (pit != prev_to.end() && pit->second != p.to && pit->second == p.from) {
                        ++total_going_in_hops;
                        const uint8_t gkind = p.goal < 4u ? p.goal : static_cast<uint8_t>(npc::StreetNet::AnyDoor);
                        const uint32_t tree_next = cvs[p.from].to_door[gkind];
                        if (tree_next != npc::StreetNet::kNone && p.to != tree_next) ++alt_going_in_hops;
                    }
                    prev_to[p.actor_id] = p.to;
                }
            }
            last.swap(cur);

            if (f % 30 == 29) {
                for (auto it = tracked_comp_to_ldr.begin(); it != tracked_comp_to_ldr.end();) {
                    const auto* cp = r.crowd.findActor(it->first);
                    const auto* lp = r.crowd.findActor(it->second);
                    if (!cp) {
                        it = tracked_comp_to_ldr.erase(it);
                    } else if (!lp || lp->act == npc::LiveCrowd::Person::Act::Entering) {
                        if (leader_gone_frame.find(it->first) == leader_gone_frame.end()) {
                            leader_gone_frame[it->first] = f;
                        }
                        if (cp->group_leader == 0u) {
                            ++entry_detach_ok;
                            it = tracked_comp_to_ldr.erase(it);
                        } else {
                            ++it;
                        }
                    } else {
                        ++it;
                    }
                }
            }
        }
        // Any tracked companion whose leader vanished/entered at least 15 s before end of run must have detached.
        for (const auto& kv : tracked_comp_to_ldr) {
            const auto* cp = r.crowd.findActor(kv.first);
            const auto git = leader_gone_frame.find(kv.first);
            if (cp && git != leader_gone_frame.end() && (60 * 60 - git->second) > 60 * 15 && cp->group_leader != 0u) {
                ++entry_detach_fail;
            }
        }
        std::printf("[city] multi-route going_in: %u/%u non-tree hops, entry_detach ok=%u fail=%u, leapt=%u\n",
                    alt_going_in_hops, total_going_in_hops, entry_detach_ok, entry_detach_fail, leapt);
        CHECK(leapt == 0u);
        CHECK(total_going_in_hops > 20u);
        CHECK(alt_going_in_hops > 5u);
        CHECK(entry_detach_ok > 0u);
        CHECK(entry_detach_fail == 0u);
    }
}

void testOctagonalPlatformAndStairApron() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.base = 40.0;
    g.hill = 0.0;
    g.city.residents = 8000;
    constexpr uint32_t kPlatId = 888u;
    constexpr double kPlatAlt = 40.0;
    constexpr double kPlatHalf = 825.0; // 1650x1650 ft octagonal platform

    // Ground Platform: 1650x1650 ft, 33-ft perimeter walls, 8 gates (4 cardinal + 4 diagonal at (+-580, +-580)).
    g.add(37, 0, 0, kPlatAlt, 0.0, kPlatHalf, kPlatHalf, 33.0, kPlatId, false);
    {
        OsmBuildingInfo& pb = g.buildings.back();
        pb.hull_min[0] = -825.0f; pb.hull_min[1] = -825.0f; pb.hull_min[2] = 0.0f;
        pb.hull_max[0] =  825.0f; pb.hull_max[1] =  825.0f; pb.hull_max[2] = 33.0f;
        pb.site_min[0] = -860.0f; pb.site_min[1] = -860.0f; pb.site_min[2] = -5.0f;
        pb.site_max[0] =  860.0f; pb.site_max[1] =  860.0f; pb.site_max[2] = 0.0f;
        pb.entrance_count = 8u;
        g.w.place( 825.0,    0.0, kPlatAlt + 0.1, pb.entrances[0]);
        g.w.place(-825.0,    0.0, kPlatAlt + 0.1, pb.entrances[1]);
        g.w.place(   0.0,  825.0, kPlatAlt + 0.1, pb.entrances[2]);
        g.w.place(   0.0, -825.0, kPlatAlt + 0.1, pb.entrances[3]);
        g.w.place( 580.0,  580.0, kPlatAlt + 0.1, pb.entrances[4]);
        g.w.place(-580.0,  580.0, kPlatAlt + 0.1, pb.entrances[5]);
        g.w.place( 580.0, -580.0, kPlatAlt + 0.1, pb.entrances[6]);
        g.w.place(-580.0, -580.0, kPlatAlt + 0.1, pb.entrances[7]);
    }
    g.decks.push_back({ kPlatId, 0.0, 0.0, kPlatHalf, kPlatAlt });

    // Octagonal surface sampler: inside |e| <= 825, |n| <= 825, |e| + |n| <= 1166 -> OSM_SURFACE_PLATFORM (888).
    // Outside corners inside [-825..825] where |e| + |n| > 1166 return OSM_SURFACE_TERRAIN (platform_id = 0).
    g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
        (void)ref;
        mock::City* c = mock::City::of(s);
        ++c->samples;
        double e = 0.0, n = 0.0;
        c->w.flat(at, e, n);
        const double ae = std::fabs(e);
        const double an = std::fabs(n);
        out->size = sizeof(*out);
        out->has_surface = 1u;
        out->sea_depth_ft = 0.0f;
        const bool in_octagon = (ae <= 825.0 && an <= 825.0 && (ae + an) <= 1166.0);
        if (ae <= 2.5 && std::fabs(n - 14.0) <= 1.5) {
            // Narrow inland building's elevated z = 8.2 ft stair landing.
            const double alt = 40.0 + 8.2;
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = 888u;
            out->alt_msl = static_cast<float>(alt);
            c->w.place(e, n, alt, out->surface_xyz);
        } else if (in_octagon) {
            const bool cardinal_gate = (ae >= 798.0 && an <= 26.0) || (an >= 798.0 && ae <= 26.0);
            const bool diag_gate = std::fabs(ae - 580.0) <= 28.0 && std::fabs(an - 580.0) <= 28.0;
            const bool near_wall = (ae >= 804.0 || an >= 804.0 || (ae + an) >= 1140.0);
            const bool on_parapet = near_wall && !cardinal_gate && !diag_gate;
            const double alt = on_parapet ? (40.0 + 33.0) : 40.0;
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = 888u;
            out->alt_msl = static_cast<float>(alt);
            c->w.place(e, n, alt, out->surface_xyz);
        } else {
            const double alt = c->ground(e, n);
            out->surface_kind = OSM_SURFACE_TERRAIN;
            out->platform_id = 0u;
            out->alt_msl = static_cast<float>(alt);
            c->w.place(e, n, alt, out->surface_xyz);
        }
        return 1u;
    };

    // Narrow 20x20 ft inland building at (0, 0) with elevated z = 8.2 ft stair apron at (0, 14).
    const uint32_t narrow_h = g.add(105, 0.0, 0.0, kPlatAlt, 0.0, 10.0, 10.0, 35.0, kPlatId, false);
    {
        OsmBuildingInfo& b = g.buildings.back();
        b.hull_min[2] = -120.0f;
        b.site_min[0] = -10.0f; b.site_min[1] = -10.0f; b.site_min[2] = -5.0f;
        b.site_max[0] =  10.0f; b.site_max[1] =  10.0f; b.site_max[2] =  0.0f;
        b.entrance_count = 1u;
        const float loc[3] = { 0.0f, 10.0f, 8.2f };
        npc::StreetNet::toWorld(b.transform, loc, b.entrances[0]);
    }
    // Second inland building nearby (still > 700 ft from the diagonal gate at (580, 580)).
    const uint32_t inland2_h = g.add(104, 80.0, 0.0, kPlatAlt, 0.0, 20.0, 20.0, 40.0, kPlatId, true);
    (void)inland2_h;
    // Unloaded building (!has_hull) with deep foundation skirt (site_min[2] = -120, site_max[2] = 0).
    const uint32_t unloaded_h = g.add(102, -90.0, 0.0, kPlatAlt, 0.0, 20.0, 20.0, 40.0, kPlatId, false);
    {
        OsmBuildingInfo& b = g.buildings.back();
        b.design_loaded = 0u;
        b.hull_min[0] = b.hull_min[1] = b.hull_min[2] = 0.0f;
        b.hull_max[0] = b.hull_max[1] = b.hull_max[2] = 0.0f;
        b.site_min[0] = -20.0f; b.site_min[1] = -20.0f; b.site_min[2] = -120.0f;
        b.site_max[0] =  20.0f; b.site_max[1] =  20.0f; b.site_max[2] =    0.0f;
    }

    // Outside road starting right outside NE diagonal gate (620, 620) -> (800, 800) -> (1100, 800) with district buildings.
    g.road(620.0, 620.0, 800.0, 800.0, 24.0f);
    g.road(800.0, 800.0, 1100.0, 800.0, 24.0f);
    const uint32_t out_bld_h = g.add(20, 920.0, 855.0, kPlatAlt, 0.0, 25.0, 25.0, 40.0, 0u, true);
    g.add(22, 1050.0, 855.0, kPlatAlt, 0.0, 25.0, 25.0, 40.0, 0u, true);

    Run r;
    r.crowd.forceOutdoorsByDay(120u);
    r.at(400.0, 400.0, 2.0);
    r.run(14);
    CHECK(r.crowd.settled());

    const npc::StreetNet& net = r.crowd.net();
    const auto& vs = net.vertices();
    const auto& ls = net.links();

    uint32_t gate_good = 0u, corner_deck_bad = 0u;
    for (const auto& v : vs) {
        if (v.ground != npc::StreetNet::Ground::Good) continue;
        if (v.is_gate) ++gate_good;
        if (v.place == npc::StreetNet::Place::Deck) {
            double ve = 0.0, vn = 0.0;
            g.w.flat(v.p, ve, vn);
            if (std::fabs(ve) + std::fabs(vn) > 1170.0) ++corner_deck_bad;
        }
    }
    CHECK(gate_good >= 24u);
    CHECK(corner_deck_bad == 0u);

    // Unloaded building with deep foundation skirt stays solid with lifted top.
    const npc::StreetNet::Block* unloaded_blk = net.findBlock(unloaded_h);
    CHECK(unloaded_blk != nullptr && unloaded_blk->solid && unloaded_blk->hi[2] >= unloaded_blk->ground_z + 8.0f);

    // Zero non-gate usable links cross the octagonal wall.
    uint32_t oct_wall_cross = 0u;
    for (uint32_t vi = 0; vi < vs.size(); ++vi) {
        if (vs[vi].is_gate || vs[vi].ground != npc::StreetNet::Ground::Good) continue;
        double ae = 0.0, an = 0.0;
        g.w.flat(vs[vi].p, ae, an);
        const bool a_in = std::fabs(ae) < 818.0 && std::fabs(an) < 818.0 && (std::fabs(ae) + std::fabs(an)) < 1158.0;
        const bool a_out = std::fabs(ae) > 832.0 || std::fabs(an) > 832.0 || (std::fabs(ae) + std::fabs(an)) > 1174.0;
        for (uint32_t li = vs[vi].first; li < vs[vi].first + vs[vi].count; ++li) {
            const uint32_t wi = ls[li].to;
            if (wi <= vi || vs[wi].is_gate || !net.usable(vi, ls[li])) continue;
            double be = 0.0, bn = 0.0;
            g.w.flat(vs[wi].p, be, bn);
            const bool b_in = std::fabs(be) < 818.0 && std::fabs(bn) < 818.0 && (std::fabs(be) + std::fabs(bn)) < 1158.0;
            const bool b_out = std::fabs(be) > 832.0 || std::fabs(bn) > 832.0 || (std::fabs(be) + std::fabs(bn)) > 1174.0;
            if ((a_in && b_out) || (a_out && b_in)) ++oct_wall_cross;
        }
    }
    CHECK(oct_wall_cross == 0u);

    uint32_t narrow_apron = npc::StreetNet::kNone, out_apron = npc::StreetNet::kNone;
    for (const auto& dr : net.doors()) {
        if (dr.building == narrow_h) narrow_apron = dr.apron;
        if (dr.building == out_bld_h) out_apron = dr.apron;
    }
    CHECK(narrow_apron != npc::StreetNet::kNone && vs[narrow_apron].ground == npc::StreetNet::Ground::Good);
    CHECK(out_apron != npc::StreetNet::kNone && vs[out_apron].ground == npc::StreetNet::Ground::Good);

    // Narrow building's z = 8.2 ft elevated-stair apron has usable links to its Frontage.
    bool narrow_has_frontage_link = false;
    if (narrow_apron != npc::StreetNet::kNone) {
        const auto& av = vs[narrow_apron];
        for (uint32_t li = av.first; li < av.first + av.count; ++li) {
            if (net.usable(narrow_apron, ls[li]) && vs[ls[li].to].place == npc::StreetNet::Place::Frontage) {
                narrow_has_frontage_link = true;
            }
        }
    }
    CHECK(narrow_has_frontage_link);

    // Inland narrow building at (0, 0) reaches the NE diagonal gate AND walks out onto the outside road to out_bld_h!
    bool reached_diag_gate = false, reached_out_road = false, reached_out_bld = false;
    if (narrow_apron != npc::StreetNet::kNone) {
        std::vector<uint8_t> seen(vs.size(), 0u);
        std::vector<uint32_t> q;
        seen[narrow_apron] = 1u;
        q.push_back(narrow_apron);
        for (size_t qi = 0; qi < q.size(); ++qi) {
            const uint32_t cur = q[qi];
            if (cur == out_apron) reached_out_bld = true;
            if (vs[cur].is_gate) {
                double ve = 0.0, vn = 0.0;
                g.w.flat(vs[cur].p, ve, vn);
                if (ve > 520.0 && vn > 520.0) reached_diag_gate = true;
            }
            if (vs[cur].place == npc::StreetNet::Place::Road) {
                double ve = 0.0, vn = 0.0;
                g.w.flat(vs[cur].p, ve, vn);
                if (ve + vn > 1200.0) reached_out_road = true;
            }
            for (uint32_t li = vs[cur].first; li < vs[cur].first + vs[cur].count; ++li) {
                const uint32_t nxt = ls[li].to;
                if (seen[nxt] || !net.usable(cur, ls[li])) continue;
                seen[nxt] = 1u;
                q.push_back(nxt);
            }
        }
    }
    std::printf("[city] octagonal platform: %u gate verts, corner_deck_bad=%u, oct_wall_cross=%u, stair_frontage=%d, diag_gate=%d, out_road=%d, out_bld=%d\n",
                gate_good, corner_deck_bad, oct_wall_cross, int(narrow_has_frontage_link),
                int(reached_diag_gate), int(reached_out_road), int(reached_out_bld));
    CHECK(reached_diag_gate);
    CHECK(reached_out_road);
    CHECK(reached_out_bld);
}

void testDoorwayInflowSpread() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    Run r;
    r.at(10, 60, 0);
    r.clock.hour_24 = 12.0f;
    r.clock.is_night = false;
    r.run(10);
    CHECK(r.crowd.settled());

    // Nightfall shift change without danger hazard: walkers spread across multiple doors rather than dogpiling one.
    r.clock.hour_24 = 3.0f;
    r.clock.is_night = true;
    r.setup.night = npc::NightCrowd::Off;

    std::map<uint32_t, At> last;
    std::map<uint32_t, OsmBuilding> entered_actor_bld;
    std::map<OsmBuilding, uint32_t> entries_per_door;
    uint32_t leapt = 0u;
    for (int f = 0; f < 60 * 90; ++f) {
        r.tick(1.0 / 60.0);
        std::map<uint32_t, At> cur;
        for (size_t i = 0; i < r.crowd.people().size(); ++i) {
            const auto& p = r.crowd.people()[i];
            const At pt = drawn(r, i);
            cur[p.actor_id] = pt;
            const auto it = last.find(p.actor_id);
            if (it != last.end() && apart(pt, it->second.data()) > 0.35) ++leapt;
            if (p.act == npc::LiveCrowd::Person::Act::Entering && p.building != 0u &&
                entered_actor_bld.find(p.actor_id) == entered_actor_bld.end()) {
                entered_actor_bld[p.actor_id] = p.building;
                ++entries_per_door[p.building];
            }
        }
        last.swap(cur);
    }
    const uint32_t total_entries = static_cast<uint32_t>(entered_actor_bld.size());
    uint32_t max_single = 0u;
    for (const auto& kv : entries_per_door) max_single = std::max(max_single, kv.second);
    const double max_share = total_entries ? (static_cast<double>(max_single) / static_cast<double>(total_entries)) : 1.0;
    std::printf("[city] doorway inflow spread: %u entries across %zu doors, max single door %u (%.1f%%), leapt=%u\n",
                total_entries, entries_per_door.size(), max_single, max_share * 100.0, leapt);
    CHECK(leapt == 0u);
    CHECK(total_entries >= 40u);
    CHECK(entries_per_door.size() >= 8u);
    CHECK(max_share <= 0.40);
}

void testPlatformStreamingAndInternalRoadNet() {
    // 1. design_loaded 0 -> 1 streaming invalidates cached terrain samples on the platform so Deck vertices ground as Good.
    {
        g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
        g.base = 40.0;
        g.hill = 0.0;
        g.city.residents = 2000;
        constexpr uint32_t kPlatId = 901u;
        constexpr double kPlatAlt = 40.0;
        constexpr double kPlatHalf = 300.0;

        g.add(37, 0.0, 0.0, kPlatAlt, 0.0, kPlatHalf, kPlatHalf, 33.0, kPlatId, false);
        {
            OsmBuildingInfo& pb = g.buildings.back();
            pb.design_loaded = 0u;
            pb.hull_min[0] = -300.0f; pb.hull_min[1] = -300.0f; pb.hull_min[2] = 0.0f;
            pb.hull_max[0] =  300.0f; pb.hull_max[1] =  300.0f; pb.hull_max[2] = 33.0f;
            pb.site_min[0] = -320.0f; pb.site_min[1] = -320.0f; pb.site_min[2] = -5.0f;
            pb.site_max[0] =  320.0f; pb.site_max[1] =  320.0f; pb.site_max[2] = 0.0f;
            pb.entrance_count = 0u;
        }
        const uint32_t bld_h = g.add(105, 0.0, 0.0, kPlatAlt, 0.0, 30.0, 30.0, 45.0, kPlatId, true);
        g.decks.push_back({ kPlatId, 0.0, 0.0, kPlatHalf, kPlatAlt });

        g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
            (void)ref;
            mock::City* c = mock::City::of(s);
            ++c->samples;
            double e = 0.0, n = 0.0;
            c->w.flat(at, e, n);
            out->size = sizeof(*out);
            out->has_surface = 1u;
            out->sea_depth_ft = 0.0f;
            const bool loaded = !c->buildings.empty() && c->buildings[0].design_loaded != 0u;
            if (loaded && std::fabs(e) <= 300.0 && std::fabs(n) <= 300.0) {
                out->surface_kind = OSM_SURFACE_PLATFORM;
                out->platform_id = 901u;
                out->alt_msl = 40.0f;
                c->w.place(e, n, 40.0, out->surface_xyz);
            } else {
                const double alt = c->ground(e, n);
                out->surface_kind = OSM_SURFACE_TERRAIN;
                out->platform_id = 0u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            }
            return 1u;
        };

        Run r;
        r.at(0.0, 0.0, 2.0);
        r.run(8.0);
        const npc::StreetNet& net0 = r.crowd.net();
        CHECK(net0.grounded());
        uint32_t deck_total_before = 0u, deck_good_before = 0u;
        for (const auto& v : net0.vertices()) {
            if (v.place == npc::StreetNet::Place::Deck && v.platform_id == kPlatId) {
                ++deck_total_before;
                if (v.ground == npc::StreetNet::Ground::Good) ++deck_good_before;
            }
        }
        CHECK(deck_total_before > 20u);
        CHECK(deck_good_before == 0u);

        const uint32_t gen_before = net0.generation();
        g.buildings[0].design_loaded = 1u;
        for (int t = 0; t < 240; ++t) {
            r.tick(1.0 / 30.0);
            if (r.crowd.net().generation() > gen_before && r.crowd.net().grounded()) break;
        }
        const npc::StreetNet& net1 = r.crowd.net();
        CHECK(net1.generation() > gen_before);
        CHECK(net1.grounded());
        uint32_t deck_good_after = 0u, deck_usable_links = 0u;
        for (uint32_t vi = 0; vi < net1.vertices().size(); ++vi) {
            const auto& v = net1.vertices()[vi];
            if (v.place == npc::StreetNet::Place::Deck && v.platform_id == kPlatId &&
                v.ground == npc::StreetNet::Ground::Good && v.ground_platform_id == kPlatId) {
                ++deck_good_after;
                for (uint32_t li = v.first; li < v.first + v.count; ++li) {
                    if (net1.usable(vi, net1.links()[li])) ++deck_usable_links;
                }
            }
        }
        uint32_t apron = npc::StreetNet::kNone;
        for (const auto& dr : net1.doors()) {
            if (dr.building == bld_h) apron = dr.apron;
        }
        bool apron_reaches_deck = false;
        if (apron != npc::StreetNet::kNone) {
            const auto& vs = net1.vertices();
            const auto& ls = net1.links();
            std::vector<uint8_t> seen(vs.size(), 0u);
            std::vector<uint32_t> q;
            seen[apron] = 1u;
            q.push_back(apron);
            for (size_t qi = 0; qi < q.size(); ++qi) {
                const uint32_t cur = q[qi];
                if (vs[cur].place == npc::StreetNet::Place::Deck && vs[cur].ground_platform_id == kPlatId) {
                    apron_reaches_deck = true;
                    break;
                }
                for (uint32_t li = vs[cur].first; li < vs[cur].first + vs[cur].count; ++li) {
                    const uint32_t nxt = ls[li].to;
                    if (!seen[nxt] && net1.usable(cur, ls[li])) {
                        seen[nxt] = 1u;
                        q.push_back(nxt);
                    }
                }
            }
        }
        std::printf("[city] platform stream 0->1: deck_good %u -> %u (usable links=%u, apron_reaches_deck=%d)\n",
                    deck_good_before, deck_good_after, deck_usable_links, int(apron_reaches_deck));
        CHECK(deck_good_after > 20u);
        CHECK(deck_usable_links > 20u);
        CHECK(apron_reaches_deck);
    }

    // 2. Internal OSM_SURFACE_ROAD_NET road on a walled platform carries platform_id and stays isolated from an outside road 20 ft across the wall.
    {
        g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
        g.base = 40.0;
        g.hill = 0.0;
        g.city.residents = 4000;
        constexpr uint32_t kPlatId = 902u;
        constexpr double kPlatAlt = 40.0;
        constexpr double kPlatHalf = 600.0;

        g.add(37, 0.0, 0.0, kPlatAlt, 0.0, kPlatHalf, kPlatHalf, 33.0, kPlatId, false);
        {
            OsmBuildingInfo& pb = g.buildings.back();
            pb.hull_min[0] = -600.0f; pb.hull_min[1] = -600.0f; pb.hull_min[2] = 0.0f;
            pb.hull_max[0] =  600.0f; pb.hull_max[1] =  600.0f; pb.hull_max[2] = 33.0f;
            pb.site_min[0] = -640.0f; pb.site_min[1] = -640.0f; pb.site_min[2] = -5.0f;
            pb.site_max[0] =  640.0f; pb.site_max[1] =  640.0f; pb.site_max[2] = 0.0f;
            pb.entrance_count = 4u;
            g.w.place( 600.0,    0.0, kPlatAlt + 0.1, pb.entrances[0]);
            g.w.place(-600.0,    0.0, kPlatAlt + 0.1, pb.entrances[1]);
            g.w.place(   0.0,  600.0, kPlatAlt + 0.1, pb.entrances[2]);
            g.w.place(   0.0, -600.0, kPlatAlt + 0.1, pb.entrances[3]);
        }
        g.decks.push_back({ kPlatId, 0.0, 0.0, kPlatHalf, kPlatAlt });

        // Interior building facing the internal platform road.
        const uint32_t int_bld = g.add(105, 220.0, 520.0, kPlatAlt, 0.0, 25.0, 25.0, 45.0, kPlatId, true);
        // Internal road on platform at n = 590 (10 ft inside North battlement) and outside road at n = 610 (10 ft outside; 20 ft apart across wall).
        g.road(120.0, 590.0, 420.0, 590.0, 20.0f);
        g.road(120.0, 610.0, 420.0, 610.0, 20.0f);

        g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
            (void)ref;
            mock::City* c = mock::City::of(s);
            ++c->samples;
            double e = 0.0, n = 0.0;
            c->w.flat(at, e, n);
            out->size = sizeof(*out);
            out->has_surface = 1u;
            out->sea_depth_ft = 0.0f;
            if (e >= 110.0 && e <= 430.0 && std::fabs(n - 590.0) <= 6.0) {
                out->surface_kind = OSM_SURFACE_ROAD_NET;
                out->platform_id = 902u;
                out->alt_msl = 40.0f;
                c->w.place(e, n, 40.0, out->surface_xyz);
            } else if (e >= 110.0 && e <= 430.0 && std::fabs(n - 610.0) <= 6.0) {
                out->surface_kind = OSM_SURFACE_ROAD_NET;
                out->platform_id = 0u;
                out->alt_msl = 40.0f;
                c->w.place(e, n, 40.0, out->surface_xyz);
            } else if (std::fabs(e) <= 600.0 && std::fabs(n) <= 600.0) {
                const bool east_west_gate = std::fabs(e) >= 578.0 && std::fabs(n) <= 24.0;
                const bool north_south_gate = std::fabs(n) >= 578.0 && std::fabs(e) <= 24.0;
                const bool on_parapet = (std::fabs(e) >= 594.0 || std::fabs(n) >= 594.0) && !east_west_gate && !north_south_gate;
                const double alt = on_parapet ? (40.0 + 33.0) : 40.0;
                out->surface_kind = OSM_SURFACE_PLATFORM;
                out->platform_id = 902u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            } else {
                const double alt = c->ground(e, n);
                out->surface_kind = OSM_SURFACE_TERRAIN;
                out->platform_id = 0u;
                out->alt_msl = static_cast<float>(alt);
                c->w.place(e, n, alt, out->surface_xyz);
            }
            return 1u;
        };

        Run r;
        r.at(260.0, 560.0, 2.0);
        r.run(10.0);
        const npc::StreetNet& net = r.crowd.net();
        CHECK(net.grounded());
        const auto& vs = net.vertices();
        const auto& ls = net.links();

        uint32_t int_road_good = 0u, ext_road_good = 0u, road_wall_cross = 0u;
        for (uint32_t vi = 0; vi < vs.size(); ++vi) {
            const auto& v = vs[vi];
            if (v.ground != npc::StreetNet::Ground::Good) continue;
            double ae = 0.0, an = 0.0;
            g.w.flat(v.p, ae, an);
            if (v.place == npc::StreetNet::Place::Road) {
                if (an < 600.0 && v.ground_platform_id == kPlatId) ++int_road_good;
                if (an > 600.0 && v.ground_platform_id == 0u) ++ext_road_good;
            }
            if (v.is_gate) continue;
            const bool a_in = std::fabs(ae) < 598.0 && std::fabs(an) < 598.0;
            const bool a_out = std::fabs(ae) > 602.0 || std::fabs(an) > 602.0;
            for (uint32_t li = v.first; li < v.first + v.count; ++li) {
                const uint32_t wi = ls[li].to;
                if (wi <= vi || vs[wi].is_gate || !net.usable(vi, ls[li])) continue;
                double be = 0.0, bn = 0.0;
                g.w.flat(vs[wi].p, be, bn);
                const bool b_in = std::fabs(be) < 598.0 && std::fabs(bn) < 598.0;
                const bool b_out = std::fabs(be) > 602.0 || std::fabs(bn) > 602.0;
                if ((a_in && b_out) || (a_out && b_in)) ++road_wall_cross;
            }
        }
        uint32_t int_apron = npc::StreetNet::kNone;
        for (const auto& dr : net.doors()) {
            if (dr.building == int_bld) int_apron = dr.apron;
        }
        bool bld_reaches_int_road = false;
        if (int_apron != npc::StreetNet::kNone) {
            std::vector<uint8_t> seen(vs.size(), 0u);
            std::vector<uint32_t> q;
            seen[int_apron] = 1u;
            q.push_back(int_apron);
            for (size_t qi = 0; qi < q.size(); ++qi) {
                const uint32_t cur = q[qi];
                if (vs[cur].place == npc::StreetNet::Place::Road && vs[cur].ground_platform_id == kPlatId) {
                    bld_reaches_int_road = true;
                    break;
                }
                for (uint32_t li = vs[cur].first; li < vs[cur].first + vs[cur].count; ++li) {
                    const uint32_t nxt = ls[li].to;
                    if (!seen[nxt] && !vs[nxt].is_gate && net.usable(cur, ls[li])) {
                        seen[nxt] = 1u;
                        q.push_back(nxt);
                    }
                }
            }
        }
        std::printf("[city] internal road_net on walled platform: int_road=%u, ext_road=%u, bld_reaches_int=%d, wall_cross=%u\n",
                    int_road_good, ext_road_good, int(bld_reaches_int_road), road_wall_cross);
        CHECK(int_road_good > 0u);
        CHECK(ext_road_good > 0u);
        CHECK(bld_reaches_int_road);
        CHECK(road_wall_cross == 0u);
    }
}

void testLiveCrowdSpeciesRerollOnLateResidentUpdate() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.bigCity();
    std::strcpy(g.city.resident_species, "Flycanthrope");
    g_requested_species.clear();
    g_species_archetypes.clear();

    Run r;
    r.setup.archetype = &recordingArchetypeOf;
    r.crowd.forceOutdoorsByDay(200u);
    r.at(10, 60, 0);
    r.run(8.0);
    CHECK(r.crowd.settled());
    const size_t initial_count = r.crowd.people().size();
    CHECK(initial_count >= 120u);

    std::vector<uint32_t> ids_before;
    ids_before.reserve(initial_count);
    for (const auto& p : r.crowd.people()) {
        CHECK(p.species == "Flycanthrope");
        ids_before.push_back(p.actor_id);
    }

    // Second species arrives later in the same session: existing spawned citizens must re-roll in place
    // and refresh archetype handles for every citizen (including those keeping the first species).
    std::strcpy(g.city.resident_species, "Flycanthrope=50;Chudlet=50");
    g_requested_species.clear();
    g_species_archetypes.clear();
    r.tick(1.0 / 60.0);

    CHECK(r.crowd.people().size() == initial_count);
    uint32_t fly = 0u, chud = 0u, kept_ids = 0u, fresh_arch_ok = 0u;
    for (size_t i = 0; i < r.crowd.people().size(); ++i) {
        const auto& p = r.crowd.people()[i];
        if (i < ids_before.size() && p.actor_id == ids_before[i]) ++kept_ids;
        if (p.species == "Flycanthrope") ++fly;
        else if (p.species == "Chudlet") ++chud;
        const auto it = g_species_archetypes.find(std::make_pair(p.species, p.outfit));
        if (it != g_species_archetypes.end() && r.crowd.instances()[i].archetype == it->second) ++fresh_arch_ok;
    }
    std::printf("[city] live species re-roll: %u Flycanthrope, %u Chudlet, %u/%zu kept ids, %u/%zu fresh arch\n",
                fly, chud, kept_ids, initial_count, fresh_arch_ok, initial_count);
    CHECK(kept_ids == initial_count);
    CHECK(fly >= 40u && chud >= 40u);
    CHECK(fly + chud == initial_count);
    CHECK(fresh_arch_ok == initial_count);
    CHECK(g_requested_species.size() >= initial_count);
}

void testAdjacentWalledPlatformsGateAndTerminatingRoad() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.base = 40.0;
    g.hill = 0.0;
    g.city.residents = 6000;

    constexpr uint32_t kP1 = 910u;
    constexpr uint32_t kP2 = 911u;
    constexpr double kAlt = 40.0;
    constexpr double kHalf = 220.0;

    // Platform 1 centered at (0, 0), East gate at (220, 0).
    g.add(37, 0.0, 0.0, kAlt, 0.0, kHalf, kHalf, 33.0, kP1, false);
    {
        OsmBuildingInfo& p1 = g.buildings.back();
        p1.hull_min[0] = -220.0f; p1.hull_min[1] = -220.0f; p1.hull_min[2] = 0.0f;
        p1.hull_max[0] =  220.0f; p1.hull_max[1] =  220.0f; p1.hull_max[2] = 33.0f;
        p1.site_min[0] = -230.0f; p1.site_min[1] = -230.0f; p1.site_min[2] = -5.0f;
        p1.site_max[0] =  230.0f; p1.site_max[1] =  230.0f; p1.site_max[2] = 0.0f;
        p1.entrance_count = 1u;
        g.w.place(220.0, 0.0, kAlt + 0.1, p1.entrances[0]);
    }
    g.decks.push_back({ kP1, 0.0, 0.0, kHalf, kAlt });

    // Platform 2 centered at (500, 0), West gate at (280, 0).
    g.add(37, 500.0, 0.0, kAlt, 0.0, kHalf, kHalf, 33.0, kP2, false);
    {
        OsmBuildingInfo& p2 = g.buildings.back();
        p2.hull_min[0] = -220.0f; p2.hull_min[1] = -220.0f; p2.hull_min[2] = 0.0f;
        p2.hull_max[0] =  220.0f; p2.hull_max[1] =  220.0f; p2.hull_max[2] = 33.0f;
        p2.site_min[0] = -230.0f; p2.site_min[1] = -230.0f; p2.site_min[2] = -5.0f;
        p2.site_max[0] =  230.0f; p2.site_max[1] =  230.0f; p2.site_max[2] = 0.0f;
        p2.entrance_count = 1u;
        g.w.place(280.0, 0.0, kAlt + 0.1, p2.entrances[0]);
    }
    g.decks.push_back({ kP2, 500.0, 0.0, kHalf, kAlt });

    // Buildings on Platform 1 and deep inside Platform 2 (well beyond 30 ft from the terminating road!).
    const uint32_t b1_h = g.add(105, -40.0, 60.0, kAlt, 0.0, 22.0, 22.0, 40.0, kP1, true);
    const uint32_t b2_h = g.add(104, 540.0, 70.0, kAlt, 0.0, 22.0, 22.0, 40.0, kP2, true);
    g.add(20, 540.0, -70.0, kAlt, 0.0, 22.0, 22.0, 40.0, kP2, true);

    // Road runs from Platform 1 through both gates and terminates inside Platform 2 at (332, 0),
    // leaving a > 35 ft gap to the nearest 72-ft Deck grid vertex.
    g.road(40.0, 0.0, 332.0, 0.0, 20.0f);

    g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
        (void)ref;
        mock::City* c = mock::City::of(s);
        ++c->samples;
        double e = 0.0, n = 0.0;
        c->w.flat(at, e, n);
        out->size = sizeof(*out);
        out->has_surface = 1u;
        out->sea_depth_ft = 0.0f;

        // Narrow gate openings: +-5 ft around n = 0 so gate jambs sit at |n| > 5 ft on the wall band.
        const bool in_p1 = (std::fabs(e) <= 220.0 && std::fabs(n) <= 220.0);
        const bool in_p2 = (std::fabs(e - 500.0) <= 220.0 && std::fabs(n) <= 220.0);
        const bool in_p1_gate = (e >= 200.0 && e <= 220.0 && std::fabs(n) <= 5.0);
        const bool in_p2_gate = (e >= 280.0 && e <= 300.0 && std::fabs(n) <= 5.0);

        if (e >= 210.0 && e <= 296.0 && std::fabs(n) <= 5.0) {
            // Road through the gap and right inside P2's gate returns platform_id == 0 (the exact bug trigger!).
            out->surface_kind = OSM_SURFACE_ROAD_NET;
            out->platform_id = 0u;
            out->alt_msl = 40.0f;
            c->w.place(e, n, 40.0, out->surface_xyz);
        } else if (e > 296.0 && e <= 336.0 && std::fabs(n) <= 8.0) {
            out->surface_kind = OSM_SURFACE_ROAD_NET;
            out->platform_id = 911u;
            out->alt_msl = 40.0f;
            c->w.place(e, n, 40.0, out->surface_xyz);
        } else if (e >= 36.0 && e < 210.0 && std::fabs(n) <= 8.0) {
            out->surface_kind = OSM_SURFACE_ROAD_NET;
            out->platform_id = 910u;
            out->alt_msl = 40.0f;
            c->w.place(e, n, 40.0, out->surface_xyz);
        } else if (in_p1) {
            const bool on_wall = (std::fabs(e) >= 204.0 || std::fabs(n) >= 204.0) && !in_p1_gate;
            const double alt = on_wall ? 73.0 : 40.0;
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = 910u;
            out->alt_msl = static_cast<float>(alt);
            c->w.place(e, n, alt, out->surface_xyz);
        } else if (in_p2) {
            const bool on_wall = (std::fabs(e - 500.0) >= 204.0 || std::fabs(n) >= 204.0) && !in_p2_gate;
            const double alt = on_wall ? 73.0 : 40.0;
            out->surface_kind = OSM_SURFACE_PLATFORM;
            out->platform_id = 911u;
            out->alt_msl = static_cast<float>(alt);
            c->w.place(e, n, alt, out->surface_xyz);
        } else {
            out->surface_kind = OSM_SURFACE_TERRAIN;
            out->platform_id = 0u;
            out->alt_msl = 40.0f;
            c->w.place(e, n, 40.0, out->surface_xyz);
        }
        return 1u;
    };

    Run r;
    r.crowd.forceOutdoorsByDay(160u);
    r.at(285.0, 0.0, 2.0);
    r.run(12.0);
    CHECK(r.crowd.settled());

    const npc::StreetNet& net = r.crowd.net();
    const auto& vs = net.vertices();
    const auto& ls = net.links();

    // 1. Gate links stay tightly capped (half <= 1.5f) and vi on P2 has usable links to road/interior.
    uint32_t gate_half_bad = 0u;
    bool p2_vi_linked_to_road_zero_plat = false;
    bool p2_road_linked_to_interior = false;
    for (uint32_t vi = 0; vi < vs.size(); ++vi) {
        const auto& v = vs[vi];
        if (v.ground != npc::StreetNet::Ground::Good) continue;
        for (uint32_t li = v.first; li < v.first + v.count; ++li) {
            const auto& l = ls[li];
            const auto& w = vs[l.to];
            if ((v.is_gate || w.is_gate) && l.half > 1.51f) ++gate_half_bad;
            if (v.is_gate && v.platform_id == kP2 && w.place == npc::StreetNet::Place::Road &&
                w.ground_platform_id == 0u && net.usable(vi, l)) {
                p2_vi_linked_to_road_zero_plat = true;
            }
            if (v.place == npc::StreetNet::Place::Road && v.platform_id == kP2 &&
                (w.place == npc::StreetNet::Place::Deck || w.place == npc::StreetNet::Place::Frontage ||
                 w.place == npc::StreetNet::Place::Apron || w.place == npc::StreetNet::Place::Plaza) &&
                w.platform_id == kP2 && net.usable(vi, l)) {
                p2_road_linked_to_interior = true;
            }
        }
    }
    CHECK(gate_half_bad == 0u);
    CHECK(p2_vi_linked_to_road_zero_plat);
    CHECK(p2_road_linked_to_interior);

    // 2. Full BFS reachability from Platform 1 building apron to Platform 2 building apron!
    uint32_t b1_apron = npc::StreetNet::kNone, b2_apron = npc::StreetNet::kNone;
    for (const auto& dr : net.doors()) {
        if (dr.building == b1_h) b1_apron = dr.apron;
        if (dr.building == b2_h) b2_apron = dr.apron;
    }
    CHECK(b1_apron != npc::StreetNet::kNone && b2_apron != npc::StreetNet::kNone);
    bool reached_p2_bld = false;
    if (b1_apron != npc::StreetNet::kNone && b2_apron != npc::StreetNet::kNone) {
        std::vector<uint8_t> seen(vs.size(), 0u);
        std::vector<uint32_t> q;
        seen[b1_apron] = 1u;
        q.push_back(b1_apron);
        for (size_t qi = 0; qi < q.size(); ++qi) {
            const uint32_t cur = q[qi];
            if (cur == b2_apron) { reached_p2_bld = true; break; }
            for (uint32_t li = vs[cur].first; li < vs[cur].first + vs[cur].count; ++li) {
                const uint32_t nxt = ls[li].to;
                if (!seen[nxt] && net.usable(cur, ls[li])) {
                    seen[nxt] = 1u;
                    q.push_back(nxt);
                }
            }
        }
    }
    CHECK(reached_p2_bld);

    // 3. Live walk simulation: NPCs entering Platform 2 through the gate continue deep into Platform 2
    //    (e > 360 ft) rather than hitting the gate jamb or dead-ending at e ~ 300 ft.
    std::map<uint32_t, double> max_e_after_gate;
    std::map<uint32_t, bool> passed_p2_gate_east;
    for (int f = 0; f < 60 * 60; ++f) {
        r.tick(1.0 / 60.0);
        for (size_t i = 0; i < r.crowd.people().size(); ++i) {
            const auto& p = r.crowd.people()[i];
            double pe = 0.0, pn = 0.0;
            g.w.flat(p.pos, pe, pn);
            if (pe >= 275.0 && pe <= 295.0 && std::fabs(pn) <= 6.0 && p.vel[0] > 0.5f) {
                passed_p2_gate_east[p.actor_id] = true;
            }
            if (passed_p2_gate_east[p.actor_id]) {
                auto it = max_e_after_gate.find(p.actor_id);
                if (it == max_e_after_gate.end() || pe > it->second) max_e_after_gate[p.actor_id] = pe;
            }
        }
    }
    uint32_t continued_deep = 0u;
    for (const auto& kv : max_e_after_gate) {
        if (kv.second > 360.0) ++continued_deep;
    }
    std::printf("[city] adjacent walled platforms gate+road: vi_road0=%d, road_int=%d, reach_p2=%d, deep_walkers=%u/%zu\n",
                int(p2_vi_linked_to_road_zero_plat), int(p2_road_linked_to_interior), int(reached_p2_bld),
                continued_deep, max_e_after_gate.size());
    CHECK(continued_deep >= 2u);
}

void testElevatedRampBuildingClimbAndDescend() {
    g.reset({ 2, 2818897.64, 0, 0, 0, 0 });
    g.base = 40.0;
    g.hill = 0.0;
    g.city.residents = 1000;

    // Building at (0, 0) with hy = 12, elevated entrance at local (0, 12, 8.2) -> world (0, 12, 48.2).
    const uint32_t ramp_bld = g.add(105, 0.0, 0.0, 40.0, 0.0, 16.0, 12.0, 36.0, 0u, false);
    {
        OsmBuildingInfo& b = g.buildings.back();
        b.hull_min[2] = -20.0f;
        b.site_min[0] = -16.0f; b.site_min[1] = -12.0f; b.site_min[2] = -2.0f;
        b.site_max[0] =  16.0f; b.site_max[1] =  12.0f; b.site_max[2] =  0.0f;
        b.entrance_count = 1u;
        const float loc[3] = { 0.0f, 12.0f, 8.2f };
        npc::StreetNet::toWorld(b.transform, loc, b.entrances[0]);
    }
    // Second building down the street and a road in front so a lively street forms.
    g.add(20, 120.0, 0.0, 40.0, 0.0, 16.0, 12.0, 30.0, 0u, true);
    g.road(-100.0, 45.0, 200.0, 45.0, 20.0f);

    // Surface sampler models an exterior ramp sloping linearly from y = 12 (alt 48.2) down to y = 26 (alt 40.0).
    g.table.world_surface_sample = [](void* s, const float at[3], float ref, uint32_t, OsmSurfaceSample* out) {
        (void)ref;
        mock::City* c = mock::City::of(s);
        ++c->samples;
        double e = 0.0, n = 0.0;
        c->w.flat(at, e, n);
        out->size = sizeof(*out);
        out->has_surface = 1u;
        out->surface_kind = OSM_SURFACE_TERRAIN;
        out->platform_id = 0u;
        out->sea_depth_ft = 0.0f;
        double alt = 40.0;
        if (std::fabs(e) <= 6.0 && n >= 11.0 && n <= 26.0) {
            const double t = std::clamp((26.0 - n) / 14.0, 0.0, 1.0);
            alt = 40.0 + 8.2 * t;
        }
        out->alt_msl = static_cast<float>(alt);
        c->w.place(e, n, alt, out->surface_xyz);
        return 1u;
    };

    Run r;
    r.crowd.forceOutdoorsByDay(40u);
    r.at(0.0, 34.0, 2.0);
    r.run(8.0);
    CHECK(r.crowd.settled());

    const npc::StreetNet& net = r.crowd.net();
    const npc::StreetNet::Door* ramp_door = nullptr;
    for (const auto& dr : net.doors()) {
        if (dr.building == ramp_bld) ramp_door = &dr;
    }
    CHECK(ramp_door != nullptr);
    if (!ramp_door) return;
    CHECK(ramp_door->has_threshold);
    CHECK(std::fabs(g.w.altitude(ramp_door->threshold) - 48.2) < 0.25);
    double ap_e = 0.0, ap_n = 0.0;
    g.w.flat(net.vertices()[ramp_door->apron].p, ap_e, ap_n);
    CHECK(ap_n >= 26.0);
    CHECK(std::fabs(net.vertices()[ramp_door->apron].alt - 40.0f) < 0.25f);

    // 1. Emerging: sendOut spawns at inside (48.2) -> Emerging to threshold (48.2) -> EmergingRamp down to apron (40.0) -> Street.
    r.crowd.sendOut(ramp_bld);
    uint32_t emerged_id = 0u;
    for (const auto& p : r.crowd.people()) {
        if (p.building == ramp_bld && p.act == npc::LiveCrowd::Person::Act::Emerging) {
            emerged_id = p.actor_id;
        }
    }
    CHECK(emerged_id != 0u);
    bool saw_emerging_ramp = false, emerged_to_street = false;
    double emerge_start_alt = 0.0, emerge_ramp_mid_alt = 0.0, emerge_end_alt = 999.0;
    At emerge_prev = { 0.0f, 0.0f, 0.0f };
    bool has_emerge_prev = false;
    uint32_t emerge_leapt = 0u;
    for (int f = 0; f < 60 * 15; ++f) {
        r.tick(1.0 / 60.0);
        const auto* p = r.crowd.findActor(emerged_id);
        if (!p) break;
        const At cur = { p->pos[0], p->pos[1], p->pos[2] };
        const double alt = g.w.altitude(cur.data());
        if (!has_emerge_prev) {
            emerge_start_alt = alt;
            has_emerge_prev = true;
        } else if (apart(cur, emerge_prev.data()) > 0.35) {
            ++emerge_leapt;
        }
        emerge_prev = cur;
        if (p->act == npc::LiveCrowd::Person::Act::EmergingRamp) {
            saw_emerging_ramp = true;
            if (alt > 41.5 && alt < 47.0) emerge_ramp_mid_alt = alt;
        }
        if (saw_emerging_ramp &&
            (p->act == npc::LiveCrowd::Person::Act::Street ||
             p->act == npc::LiveCrowd::Person::Act::ToGroup ||
             p->act == npc::LiveCrowd::Person::Act::Standing)) {
            emerged_to_street = true;
            emerge_end_alt = alt;
            break;
        }
    }
    CHECK(emerge_start_alt > 47.5);
    CHECK(saw_emerging_ramp);
    CHECK(emerge_ramp_mid_alt > 41.5 && emerge_ramp_mid_alt < 47.0);
    CHECK(emerged_to_street);
    CHECK(std::fabs(emerge_end_alt - 40.0) < 0.75);
    CHECK(emerge_leapt == 0u);

    // 2. Entering: nightfall sends walkers into ramp_bld via EnteringRamp (40.0 -> 48.2) then Entering (48.2 -> inside).
    r.clock.hour_24 = 3.0f;
    r.clock.is_night = true;
    r.setup.night = npc::NightCrowd::Off;
    struct ClimbTrack {
        bool saw_ramp = false;
        bool saw_mid = false;
        bool reached_entering_high = false;
        double min_alt = 999.0;
        double max_alt = 0.0;
        At prev = { 0.0f, 0.0f, 0.0f };
        bool has_prev = false;
    };
    std::map<uint32_t, ClimbTrack> climbs;
    uint32_t climb_leapt = 0u;
    for (int f = 0; f < 60 * 45; ++f) {
        r.tick(1.0 / 60.0);
        for (const auto& p : r.crowd.people()) {
            if (p.building != ramp_bld) continue;
            if (p.act != npc::LiveCrowd::Person::Act::EnteringRamp &&
                p.act != npc::LiveCrowd::Person::Act::Entering) continue;
            auto& tr = climbs[p.actor_id];
            const At cur = { p.pos[0], p.pos[1], p.pos[2] };
            const double alt = g.w.altitude(cur.data());
            if (tr.has_prev && apart(cur, tr.prev.data()) > 0.35) ++climb_leapt;
            tr.prev = cur;
            tr.has_prev = true;
            if (p.act == npc::LiveCrowd::Person::Act::EnteringRamp) {
                tr.saw_ramp = true;
                tr.min_alt = std::min(tr.min_alt, alt);
                tr.max_alt = std::max(tr.max_alt, alt);
                if (alt > 41.5 && alt < 47.0) tr.saw_mid = true;
            } else if (p.act == npc::LiveCrowd::Person::Act::Entering && tr.saw_ramp && alt > 47.5) {
                tr.reached_entering_high = true;
            }
        }
    }
    uint32_t climbed_ok = 0u;
    for (const auto& kv : climbs) {
        const auto& tr = kv.second;
        if (tr.saw_ramp && tr.saw_mid && tr.min_alt < 41.0 && tr.max_alt > 47.5 && tr.reached_entering_high) {
            ++climbed_ok;
        }
    }
    std::printf("[city] elevated ramp: emerge_mid=%.1f end=%.1f leapt=%u; enter_climbed=%u/%zu leapt=%u\n",
                emerge_ramp_mid_alt, emerge_end_alt, emerge_leapt, climbed_ok, climbs.size(), climb_leapt);
    CHECK(climbed_ok >= 1u);
    CHECK(climb_leapt == 0u);
}

} // namespace

int main() {
    testShapes();
    testEveryWorld();
    testNobodyPopsOrJumps();
    testNight();
    testWeatherAndAir();
    testSizes();
    testDecksWaterAndBuildingsThatChange();
    testTalkAndDoors();
    testMultiSpeciesCityDistribution();
    testFrontageGatesSocialGroupsAndAntiSwarm();
    testOctagonalPlatformAndStairApron();
    testDoorwayInflowSpread();
    testPlatformStreamingAndInternalRoadNet();
    testLiveCrowdSpeciesRerollOnLateResidentUpdate();
    testAdjacentWalledPlatformsGateAndTerminatingRoad();
    testElevatedRampBuildingClimbAndDescend();
    testCost();
    if (g_failures) {
        std::fprintf(stderr, "live_city_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("live_city_test: ALL TESTS PASSED\n");
    return 0;
}
