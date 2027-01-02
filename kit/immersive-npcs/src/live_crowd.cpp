// SPDX-License-Identifier: MIT
#include "live_crowd.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace npc {

namespace {

constexpr float kInnerFt = 600.0f;
constexpr float kArriveFt = 0.6f;
constexpr uint32_t kStaggerMask = 15u;
constexpr uint32_t kHashSize = 512u;
constexpr float kHashFt = 6.0f;
constexpr uint32_t kGroupSlots = 4u;
constexpr double kTurnS = 3.6;

float dist2(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}
float dist(const float a[3], const float b[3]) { return std::sqrt(dist2(a, b)); }
float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void copy3(float out[3], const float in[3]) { std::memcpy(out, in, 3 * sizeof(float)); }
void cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
bool normalize(float v[3]) {
    const float l = std::sqrt(dot(v, v));
    if (!(l > 1.0e-5f)) return false;
    for (int a = 0; a < 3; ++a) v[a] /= l;
    return true;
}
void flatten(float v[3], const float up[3]) {
    const float d = dot(v, up);
    for (int a = 0; a < 3; ++a) v[a] -= up[a] * d;
}

bool dryGround(const OsmSurfaceSample& ss) {
    return ss.surface_kind == OSM_SURFACE_BRIDGE || ss.surface_kind == OSM_SURFACE_PLATFORM || ss.surface_kind == OSM_SURFACE_ROAD_NET ||
           (ss.surface_kind != OSM_SURFACE_SEA_FLOOR && ss.sea_depth_ft <= 0.5f);
}

float smooth(float a, float b, float x) {
    const float t = std::max(0.0f, std::min(1.0f, (x - a) / (b - a)));
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

// The mod's daily routine, asked for a city where each kind of building stands for all of its kind.
RoutineEval routineAt(ShiftKind shift, float stagger, const LocalClock& clock, NpcRole role) {
    RoutineProfile prof;
    prof.shift = shift;
    prof.stagger_hours = stagger;
    prof.home_building = 1u + StreetNet::Home;
    prof.work_building = 1u + StreetNet::Work;
    prof.hangout_building = 1u + StreetNet::Leisure;
    RoutineInputs in;
    in.clock = clock;
    in.role = role;
    in.is_city = true;
    return RoutinePlanner::evaluate(prof, in);
}

// ---------------------------------------------------------------- How many people

// Weather and hazards people run from. Rain, snow, fog and ice haze only thin the streets.
bool LiveCrowd::isDanger(const OsmCityInfo& city) { return CityNav::isWeatherHazard(city); }

uint32_t LiveCrowd::outdoorsByDay(const OsmCityInfo& city, uint32_t buildings, uint32_t military, Density density) {
    float mult = 0.69f;
    if (density == Density::Low) mult = 0.38f;
    else if (density == Density::High) mult = 1.0f;
    else if (density == Density::Crowded) mult = 1.3f;
    const float morale = city.has_morale ? (0.75f + 0.25f * std::max(0.0f, std::min(1.0f, city.morale_x100 / 100.0f))) : 1.0f;
    // Bases and outposts have few residents on paper, but somebody is on duty in every building.
    float residents = static_cast<float>(city.residents);
    residents = std::max(residents, static_cast<float>(buildings) * 1.5f + static_cast<float>(military) * 3.0f);
    // A village has most of its people in view, a city a smaller and smaller part: 30 at 20 residents, 125 at 300,
    // 300 at 2,000, 1,000 at 32,000, 1,600 at 90,000.
    const float n = std::min(residents * 1.5f, 7.0f * std::pow(residents, 0.478f));
    return static_cast<uint32_t>(std::max(3.0f, n * mult * morale));
}

float LiveCrowd::shareAt(float hour, bool is_night, NightCrowd night) {
    const float h = SimClock::wrapHour24(hour);
    float dark = smooth(21.0f, 22.5f, h);
    if (h < 12.0f) dark = 1.0f - smooth(5.0f, 7.0f, h);
    // A world that keeps its dark side to the sun has no evening.
    if (is_night && h > 7.0f && h < 21.0f) dark = 1.0f;
    float at_night = 0.0f;
    switch (night) {
        case NightCrowd::Off:
            // The evening shift on its way home until half past one, then nobody.
            at_night = (h >= 21.0f || h < 1.5f) ? 0.2f : 0.0f;
            break;
        case NightCrowd::Low:    at_night = 1.0f / 6.0f; break;
        case NightCrowd::Normal: at_night = 1.0f / 3.0f; break;
        case NightCrowd::High:   at_night = 2.0f / 3.0f; break;
    }
    return 1.0f + (at_night - 1.0f) * dark;
}

// ---------------------------------------------------------------- Small things

uint32_t LiveCrowd::roll() {
    m_seed ^= m_seed << 13;
    m_seed ^= m_seed >> 17;
    m_seed ^= m_seed << 5;
    return m_seed;
}

uint32_t LiveCrowd::personRoll(Person& p) {
    p.rng ^= p.rng << 13;
    p.rng ^= p.rng >> 17;
    p.rng ^= p.rng << 5;
    return p.rng;
}

uint32_t LiveCrowd::clip(NpcState st) const {
    const uint32_t c = CrowdSim::clipForState(st);
    if (m_setup.clips && c < m_setup.clips->size() && (*m_setup.clips)[c] != 0u) return (*m_setup.clips)[c];
    return c;
}

void LiveCrowd::clear() {
    const uint32_t forced = m_forced, units = m_workUnits, serial = m_serial;
    *this = LiveCrowd{};
    m_forced = forced;
    m_workUnits = units;
    m_serial = serial;
}

const LiveCrowd::Person* LiveCrowd::findActor(uint32_t actor_id) const {
    for (const Person& p : m_people) {
        if (p.actor_id == actor_id) return &p;
    }
    return nullptr;
}

uint32_t LiveCrowd::takeArrivals() {
    const uint32_t n = m_arrivals;
    m_arrivals = 0;
    return n;
}

OsmBuilding LiveCrowd::nearestDoorBuilding(const float p[3], float most_ft) const {
    OsmBuilding best = 0;
    float bd = most_ft * most_ft;
    for (const StreetNet::Door& d : m_net.doors()) {
        const float q = dist2(d.inside, p);
        if (q < bd) {
            bd = q;
            best = d.building;
        }
    }
    return best;
}

void LiveCrowd::sendOut(OsmBuilding b) {
    if (m_people.size() >= kMaxPeople) return;
    for (uint32_t d = 0; d < m_net.doors().size(); ++d) {
        if (m_net.doors()[d].building != b) continue;
        const StreetNet::Door& dr = m_net.doors()[d];
        const StreetNet::Vertex& a = m_net.vertices()[dr.apron];
        if (a.ground != StreetNet::Ground::Good || a.count == 0u) continue;
        Person p;
        copy3(p.pos, dr.inside);
        if (dr.has_threshold) {
            copy3(p.target, dr.threshold);
            copy3(p.door_end, a.p);
            p.has_door_end = true;
        } else {
            copy3(p.target, a.p);
            p.has_door_end = false;
        }
        p.act = Person::Act::Emerging;
        p.from = p.to = dr.apron;
        p.from_key = p.to_key = a.key;
        p.generation = m_net.generation();
        p.building = dr.building;
        p.lane = roll01() + roll01() - 1.0f;
        identify(p, dr.key, dr.category, a.enclosure, a.in_enclosure || dr.enclosure_id != 0u);
        addPerson(p);
        if (d < m_doorFree.size()) m_doorFree[d] = m_now + 2.0 + 2.0 * roll01();
        return;
    }
}

bool LiveCrowd::popBanter(BanterEvent& out) {
    if (m_banter.empty()) return false;
    out = std::move(m_banter.front());
    m_banter.erase(m_banter.begin());
    return true;
}

bool LiveCrowd::routineOf(uint32_t actor_id, ActorRoutineSnapshot& out) const {
    const Person* p = findActor(actor_id);
    if (!p) return false;
    out = ActorRoutineSnapshot{};
    out.active_package = p->package;
    out.local_hour_24 = m_clock.hour_24;
    out.bound_building = p->building;
    out.watch_idx = (p->role == NpcRole::Security || p->role == NpcRole::Garrison) ? 0u : 1u;
    const char* label = RoutinePlanner::packageActivityLabel(p->package, out.watch_idx, true);
    out.activity_label = label ? label : "";
    const StreetNet::Block* k = m_net.findBlock(p->building);
    const bool home = k && k->category == CityBuildingCategory::Home;
    const std::string name = CrowdSim::buildingLabel(k ? &k->info : nullptr, home || !k);
    out.home_label = home ? name : "Residence";
    out.work_label = home ? "Town Square" : name;
    if (p->slot != 0xFFu) {
        for (const Person& o : m_people) {
            if (&o == p || o.slot == 0xFFu || o.to_key != p->to_key) continue;
            out.companion_slot = o.person_id;
            out.companion_tie = (o.building == p->building) ? TieKind::Household : TieKind::Friend;
            break;
        }
    }
    return true;
}

// ---------------------------------------------------------------- Where people are wanted

void LiveCrowd::makePicks() {
    Picks& k = m_picks;
    k.made_s = m_now;
    copy3(k.at, m_view.pos);
    k.generation = m_net.generation();
    k.link_sum.clear();
    k.link_from.clear();
    k.link_idx.clear();
    k.door_sum.clear();
    k.street_ft = k.links = k.doors = k.inner = 0.0f;
    k.groups = 0;

    const auto& vs = m_net.vertices();
    const auto& ls = m_net.links();
    float nearest = 1.0e30f;
    for (const auto& v : vs) {
        if (v.ground != StreetNet::Ground::Good) continue;
        const float d = dist2(v.p, m_view.pos);
        nearest = std::min(nearest, d);
        if (v.gather != 0xFFu && d < kUnseenFt * kUnseenFt) ++k.groups;
    }
    // On the street people crowd around the player; from high above the whole view counts alike.
    m_spread = std::max(300.0f, 1.3f * std::sqrt(nearest));

    static constexpr float kPlace[7] = { 1.2f, 0.75f, 0.9f, 1.5f, 0.04f, 0.4f, 1.1f };
    for (uint32_t i = 0; i < vs.size(); ++i) {
        const auto& v = vs[i];
        if (v.ground != StreetNet::Ground::Good) continue;
        for (uint32_t l = v.first; l < v.first + v.count; ++l) {
            if (ls[l].to < i || !m_net.usable(i, ls[l])) continue;
            const auto& o = vs[ls[l].to];
            const float mid[3] = { 0.5f * (v.p[0] + o.p[0]), 0.5f * (v.p[1] + o.p[1]), 0.5f * (v.p[2] + o.p[2]) };
            const float d = dist(mid, m_view.pos);
            if (d > StreetNet::kRadiusFt) continue;
            float pv = kPlace[static_cast<int>(v.place)];
            float po = kPlace[static_cast<int>(o.place)];
            if (v.place == StreetNet::Place::Deck && v.on_empty_deck) pv = 0.5f;
            if (o.place == StreetNet::Place::Deck && o.on_empty_deck) po = 0.5f;
            const float w = ls[l].len * falloff(d) * 0.5f * (pv + po);
            if (d < kUnseenFt) k.street_ft += ls[l].len;
            k.links += w;
            k.link_sum.push_back(w);
            k.link_from.push_back(i);
            k.link_idx.push_back(l);
        }
    }
    // No street gets more people than one for every eight feet of it.
    const float most = (m_want > 0u) ? k.links / (8.0f * static_cast<float>(m_want)) : 1.0e30f;
    float sum = 0.0f;
    for (size_t i = 0; i < k.link_sum.size(); ++i) {
        const auto& l = ls[k.link_idx[i]];
        const float w = std::min(k.link_sum[i], l.len * most);
        sum += w;
        k.link_sum[i] = sum;
        if (dist2(vs[k.link_from[i]].p, m_view.pos) < kInnerFt * kInnerFt) k.inner += w;
    }
    k.links = sum;

    const float h = m_clock.hour_24;
    const bool late = m_clock.is_night || h >= 21.5f || h < 5.5f;
    for (const auto& d : m_net.doors()) {
        float w = 0.0f;
        const auto& a = vs[d.apron];
        if (a.ground == StreetNet::Ground::Good && a.count > 0u) {
            w = falloff(dist(a.p, m_view.pos));
            switch (d.category) {
                case CityBuildingCategory::Home:            w *= late ? 1.0f : 1.5f; break;
                case CityBuildingCategory::TavernLeisure:   w *= late ? 6.0f : 3.0f; break;
                case CityBuildingCategory::CivicCommercial: w *= late ? 0.5f : 2.0f; break;
                case CityBuildingCategory::Industrial:      w *= late ? 0.5f : 1.0f; break;
                case CityBuildingCategory::Military:        w *= late ? 2.0f : 1.0f; break;
                case CityBuildingCategory::Infrastructure:  w = 0.0f; break;
            }
        }
        k.doors += w;
        k.door_sum.push_back(k.doors);
    }
    if (m_doorFree.size() != m_net.doors().size()) m_doorFree.assign(m_net.doors().size(), 0.0);
}

uint32_t LiveCrowd::pickDoor() {
    if (!(m_picks.doors > 0.0f) || m_picks.door_sum.size() != m_net.doors().size()) return StreetNet::kNone;
    const float at = roll01() * m_picks.doors;
    const auto it = std::upper_bound(m_picks.door_sum.begin(), m_picks.door_sum.end(), at);
    return static_cast<uint32_t>(std::min<size_t>(static_cast<size_t>(it - m_picks.door_sum.begin()), m_picks.door_sum.size() - 1u));
}

// ---------------------------------------------------------------- People come and go

void LiveCrowd::identify(Person& p, uint64_t door_key, CityBuildingCategory cat, uint16_t enclosure, bool in_enclosure) {
    const uint32_t kind = m_city.settlement_kind;
    const bool late = m_clock.is_night;
    const uint32_t r = roll() % 100u;
    p.role = NpcRole::Civilian;
    if (kind == OSM_SETTLEMENT_MILITARY_BASE || cat == CityBuildingCategory::Military) p.role = NpcRole::Garrison;
    else if (kind == OSM_SETTLEMENT_OUTPOST) p.role = NpcRole::OutpostTech;
    else if (r < (late ? 15u : 5u)) p.role = NpcRole::Security;
    else if (cat == CityBuildingCategory::Industrial && r < 75u) p.role = NpcRole::Worker;
    else if (cat == CityBuildingCategory::TavernLeisure && r < 25u) p.role = NpcRole::Shopkeeper;

    // A ringworld's air is good to breathe, whatever its buildings say; a dome holds its own.
    const bool air = m_city.has_air != 0u || enclosure != 0u || in_enclosure ||
                     m_shape.kind() == WorldShape::Ring ||
                     (m_setup.in_enclosure && !m_net.hasDomes());
    p.outfit = OSM_OUTFIT_CIVILIAN;
    if (!air) p.outfit = OSM_OUTFIT_VACSUIT;
    else if (p.role == NpcRole::Garrison) p.outfit = (r % 2u) ? OSM_OUTFIT_UNIFORM : OSM_OUTFIT_ARMOR;
    else if (p.role == NpcRole::Security) p.outfit = OSM_OUTFIT_ARMOR;
    else if (p.role == NpcRole::Worker || (p.role == NpcRole::OutpostTech && r % 3u)) p.outfit = OSM_OUTFIT_WORKWEAR;

    const uint32_t ordinal = (roll() >> 4) % 48u;
    p.person_id = 1000u + static_cast<uint32_t>(IdentityStore::hashPair(door_key, ordinal * 8u + static_cast<uint32_t>(cat)) % 0x7FFFFFFFull);
    p.door_key = door_key;
    RoutineProfile prof = RoutinePlanner::assignCityProfile(m_cityId, p.person_id, p.role, NavDomainKey::terrain(), {}, {});
    p.shift = prof.shift;
    p.stagger = prof.stagger_hours;
    const RoutineEval now = routineAt(p.shift, p.stagger, m_clock, p.role);
    const bool on_duty = p.role == NpcRole::Garrison || p.role == NpcRole::Security;
    // Whoever is out during working hours has an errand to run, and at night nobody is asleep on the street.
    p.package = on_duty ? PackageKind::Work
              : now.package == PackageKind::Work ? PackageKind::Errand
              : now.package == PackageKind::Sleep ? PackageKind::Leisure : now.package;
}

void LiveCrowd::addPerson(const Person& in) {
    Person p = in;
    p.actor_id = kActorBase + (m_serial++ & 0x00FFFFFFu);
    p.rng = roll() | 1u;
    if (p.lane == 0.0f && p.group_leader == 0u) {
        p.lane = roll01() + roll01() - 1.0f;
    }
    p.stay_until = m_now + 120.0 + 240.0 * roll01();

    OsmActorInstance inst = {};
    inst.actor_id = p.actor_id;
    inst.tint_rgba = 0xFFFFFFFFu;
    inst.light[0] = inst.light[1] = inst.light[2] = 1.0f;
    inst.light[3] = -1.0f;
    inst.phase_a = roll01();
    const std::string picked_sp = pickWeightedSpecies(m_speciesPool, m_cityId ^ static_cast<uint64_t>(p.person_id));
    p.species = picked_sp;
    float base_speed = (in.speed > 0.0f) ? in.speed : 4.6f;
    if (m_setup.ids) {
        const NpcIdentity id = m_setup.ids->generate(m_cityId, p.person_id, nullptr,
                                                     picked_sp.empty() ? nullptr : picked_sp.c_str(),
                                                     p.outfit, m_setup.names, m_setup.species, m_city.empire_id);
        p.scale = id.scale;
        base_speed = id.walk_speed;
        p.trait = id.trait;
        inst.tint_rgba = id.accent_primary_rgba;
        if (m_setup.archetype) inst.archetype = m_setup.archetype(id.species, p.outfit);
    }
    if (p.group_leader != 0u) {
        p.speed = std::clamp((in.speed > 0.0f) ? in.speed : base_speed, 3.5f, 6.2f);
    } else if (in.speed == 0.0f) {
        // Group leader: relaxed pace so brisk solo commuters naturally overtake walking groups.
        p.speed = std::clamp(base_speed * (0.84f + 0.14f * roll01()), 3.5f, 6.2f);
    } else {
        // Solo pedestrian: varied walking pace.
        p.speed = std::clamp(base_speed * (0.82f + 0.42f * roll01()), 3.5f, 6.2f);
    }
    inst.flags = static_cast<uint32_t>(OSM_ACTOR_INTERACTABLE | OSM_ACTOR_LOD_FAR) |
                 (m_setup.shadows ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
    inst.clip_a = inst.clip_b = clip(p.state);
    p.near = m_view.valid && dist2(p.pos, m_view.pos) < kNearFt * kNearFt;
    m_shape.up(p.pos, p.up);
    m_people.push_back(p);
    m_inst.push_back(inst);
    const uint32_t i = static_cast<uint32_t>(m_people.size()) - 1u;
    Person& q = m_people[i];
    if (q.act == Person::Act::Standing) {
        orient(i);
    } else {
        walkTo(q, q.target, &m_view);
        copy3(q.fwd, q.face);
        orient(i);
        setState(i, NpcState::Walk);
    }
}

bool LiveCrowd::addAtDoor(uint32_t door) {
    if (door >= m_net.doors().size() || m_people.size() >= kMaxPeople) return false;
    const StreetNet::Door& d = m_net.doors()[door];
    const StreetNet::Vertex& a = m_net.vertices()[d.apron];
    if (a.ground != StreetNet::Ground::Good || a.count == 0u) return false;

    uint32_t want_companions = 0u;
    if (!m_danger && m_people.size() + 2u <= m_want && m_people.size() + 2u <= kMaxPeople) {
        const uint32_t gr = roll() % 100u;
        if (gr < 20u) want_companions = 1u;
        else if (gr < 32u && m_people.size() + 3u <= m_want && m_people.size() + 3u <= kMaxPeople) want_companions = 2u;
    }

    Person p;
    copy3(p.pos, d.inside);
    if (d.has_threshold) {
        copy3(p.target, d.threshold);
        copy3(p.door_end, a.p);
        p.has_door_end = true;
    } else {
        copy3(p.target, a.p);
        p.has_door_end = false;
    }
    p.act = Person::Act::Emerging;
    p.from = p.to = d.apron;
    p.from_key = p.to_key = a.key;
    p.generation = m_net.generation();
    p.building = d.building;
    p.lane = roll01() + roll01() - 1.0f;
    if (want_companions == 2u) p.lane *= 0.55f;
    if (want_companions > 0u) p.speed = 0.0f;
    identify(p, d.key, d.category, a.enclosure, a.in_enclosure || d.enclosure_id != 0u);
    addPerson(p);

    uint32_t spawned_companions = 0u;
    if (want_companions > 0u) {
        const uint32_t leader_idx = static_cast<uint32_t>(m_people.size()) - 1u;
        const uint32_t leader_id = m_people[leader_idx].actor_id;
        const float leader_speed = m_people[leader_idx].speed;
        const float leader_lane = m_people[leader_idx].lane;
        const uint8_t leader_goal = m_people[leader_idx].goal;

        float dir[3] = { a.p[0] - d.inside[0], a.p[1] - d.inside[1], a.p[2] - d.inside[2] };
        float u[3], right[3];
        m_shape.up(a.p, u);
        flatten(dir, u);
        bool has_basis = normalize(dir);
        if (has_basis) {
            cross(dir, u, right);
            has_basis = normalize(right);
        }
        if (has_basis) {
            float prev_pos[3] = { d.inside[0], d.inside[1], d.inside[2] };
            for (uint32_t ci = 0u; ci < want_companions && m_people.size() < kMaxPeople && m_people.size() < m_want; ++ci) {
                Person c;
                c.act = Person::Act::Emerging;
                c.from = c.to = d.apron;
                c.from_key = c.to_key = a.key;
                c.generation = m_net.generation();
                c.building = d.building;
                c.lane = leader_lane;
                c.goal = leader_goal;
                c.group_leader = leader_id;
                c.speed = leader_speed;
                const float sign = (want_companions == 2u)
                                       ? ((ci == 0u) ? 1.0f : -1.0f)
                                       : ((leader_lane > 0.2f) ? -1.0f : (leader_lane < -0.2f) ? 1.0f : ((roll() & 1u) ? 1.0f : -1.0f));
                c.group_lat = sign * (2.4f + 0.8f * roll01());
                c.group_lag = (ci == 0u) ? (0.4f + 0.7f * roll01()) : (0.8f + 0.7f * roll01());

                // Stagger companions back along the doorway threshold so they file cleanly out the door >= 1.8 ft apart.
                const float back = (ci == 0u) ? (2.0f + c.group_lag) : (4.2f + c.group_lag);
                for (int k = 0; k < 3; ++k) c.pos[k] = d.inside[k] - dir[k] * back;
                if (dist(c.pos, d.inside) < 1.8f || (ci > 0u && dist(c.pos, prev_pos) < 1.8f)) continue;
                float apron_tgt[3];
                copy3(apron_tgt, a.p);
                float side_tgt[3];
                const float apron_lat = std::clamp(c.group_lat, -2.5f, 2.5f);
                for (int k = 0; k < 3; ++k) side_tgt[k] = a.p[k] + right[k] * apron_lat;
                if (m_net.clear(m_shape, a.p, side_tgt, 0.8f)) copy3(apron_tgt, side_tgt);
                if (d.has_threshold) {
                    copy3(c.target, d.threshold);
                    copy3(c.door_end, apron_tgt);
                    c.has_door_end = true;
                } else {
                    copy3(c.target, apron_tgt);
                    c.has_door_end = false;
                }
                identify(c, d.key, d.category, a.enclosure, a.in_enclosure || d.enclosure_id != 0u);
                addPerson(c);
                copy3(prev_pos, c.pos);
                ++spawned_companions;
            }
        }
    }
    if (door < m_doorFree.size()) {
        m_doorFree[door] = m_now + 2.0 + 2.0 * roll01() + 0.8 * static_cast<double>(spawned_companions);
    }
    return true;
}

bool LiveCrowd::addOnStreet(bool unseen_only) {
    if (!(m_picks.links > 0.0f) || m_picks.generation != m_net.generation() || m_people.size() >= kMaxPeople) return false;
    const float at = roll01() * m_picks.links;
    size_t n = static_cast<size_t>(std::upper_bound(m_picks.link_sum.begin(), m_picks.link_sum.end(), at) - m_picks.link_sum.begin());
    n = std::min(n, m_picks.link_sum.size() - 1u);
    uint32_t from = m_picks.link_from[n];
    const StreetNet::Link& l = m_net.links()[m_picks.link_idx[n]];
    uint32_t to = l.to;
    if (!m_net.usable(from, l)) return false;
    if (roll() & 64u) std::swap(from, to);
    const auto& vs = m_net.vertices();

    uint32_t want_companions = 0u;
    if (!m_danger && m_people.size() + 2u <= m_want && m_people.size() + 2u <= kMaxPeople) {
        const uint32_t gr = roll() % 100u;
        if (gr < 20u) want_companions = 1u;
        else if (gr < 32u && m_people.size() + 3u <= m_want && m_people.size() + 3u <= kMaxPeople) want_companions = 2u;
    }

    Person p;
    p.from = from;
    p.to = to;
    p.from_key = vs[from].key;
    p.to_key = vs[to].key;
    p.generation = m_net.generation();
    p.half = l.half;
    p.on_road = l.road;
    p.lane = roll01() + roll01() - 1.0f;
    if (want_companions == 2u) {
        p.lane = p.on_road ? (0.35f + 0.30f * (roll01() - 0.5f)) : (p.lane * 0.55f);
    }

    // Whoever is put down in the middle of a street came from the nearest door.
    uint32_t v = from;
    for (int s = 0; s < 64 && vs[v].door == StreetNet::kNone && vs[v].to_door[StreetNet::AnyDoor] != StreetNet::kNone; ++s) {
        v = vs[v].to_door[StreetNet::AnyDoor];
    }
    uint64_t key = vs[v].key;
    CityBuildingCategory cat = CityBuildingCategory::CivicCommercial;
    bool enclosed = vs[from].in_enclosure || vs[v].in_enclosure;
    uint32_t door_idx = vs[v].door;
    if (door_idx == StreetNet::kNone) {
        // Under slow grounding ticks or beyond 64 hops, to_door[AnyDoor] can still be kNone;
        // fall back to the nearest published door in the same dome enclosure slot.
        float best_d2 = 1.0e30f;
        const auto& ds = m_net.doors();
        for (uint32_t di = 0; di < ds.size(); ++di) {
            if (ds[di].apron >= vs.size() || vs[ds[di].apron].enclosure != vs[from].enclosure) continue;
            const float d2 = dist2(vs[ds[di].apron].p, vs[from].p);
            if (d2 < best_d2) {
                best_d2 = d2;
                door_idx = di;
            }
        }
    }
    if (door_idx != StreetNet::kNone) {
        const StreetNet::Door& d = m_net.doors()[door_idx];
        key = d.key;
        cat = d.category;
        p.building = d.building;
        if (d.enclosure_id != 0u) enclosed = true;
    }
    identify(p, key, cat, vs[from].enclosure, enclosed);

    float a[3], b[3];
    streetTarget(p, from, to, l.half, p.on_road, b);
    const float shift[3] = { b[0] - vs[to].p[0], b[1] - vs[to].p[1], b[2] - vs[to].p[2] };
    for (int c = 0; c < 3; ++c) a[c] = vs[from].p[c] + shift[c];
    const float t = roll01();
    for (int c = 0; c < 3; ++c) p.pos[c] = a[c] + (b[c] - a[c]) * t;
    copy3(p.target, b);
    const float d = dist(p.pos, m_view.pos);
    if (unseen_only ? d < kUnseenFt : d < 12.0f) return false;

    // Some of them stand together, where there is room.
    float c[3];
    const uint8_t taken = to < m_slots.size() ? m_slots[to] : 0xFFu;
    if (taken != 0x0Fu && taken != 0xFFu && (roll() % 100u) < 45u && m_net.gatherCenter(m_shape, to, c)) {
        uint32_t s = 0;
        while (taken & (1u << s)) ++s;
        float e[3], nn[3], u[3];
        m_shape.compass(c, e, nn, u);
        const float ang = 0.785f + static_cast<float>(s) * 1.5708f + (roll01() - 0.5f) * 0.5f;
        const float rad = 2.8f + 1.0f * roll01();
        float q[3];
        for (int k = 0; k < 3; ++k) q[k] = c[k] + (e[k] * std::cos(ang) + nn[k] * std::sin(ang)) * rad;
        if (!unseen_only || dist(q, m_view.pos) >= kUnseenFt) {
            m_slots[to] = static_cast<uint8_t>(taken | (1u << s));
            p.slot = static_cast<uint8_t>(s);
            p.act = Person::Act::Standing;
            p.state = NpcState::Idle;
            p.wait_until = m_now + 5.0 + 40.0 * roll01();
            copy3(p.pos, q);
            for (int k = 0; k < 3; ++k) p.face[k] = c[k] - q[k];
            flatten(p.face, u);
            if (!normalize(p.face)) copy3(p.face, e);
            copy3(p.fwd, p.face);
            want_companions = 0u;
        }
    }
    if (want_companions > 0u) p.speed = 0.0f;
    addPerson(p);

    if (want_companions > 0u) {
        const uint32_t leader_idx = static_cast<uint32_t>(m_people.size()) - 1u;
        const uint32_t leader_id = m_people[leader_idx].actor_id;
        const float leader_speed = m_people[leader_idx].speed;
        const float leader_lane = m_people[leader_idx].lane;
        const uint8_t leader_goal = m_people[leader_idx].goal;
        float leader_pos[3];
        copy3(leader_pos, m_people[leader_idx].pos);
        float first_comp_pos[3] = { 0.0f, 0.0f, 0.0f };
        bool has_first_comp = false;

        for (uint32_t ci = 0u; ci < want_companions && m_people.size() < kMaxPeople && m_people.size() < m_want; ++ci) {
            Person comp;
            comp.from = from;
            comp.to = to;
            comp.from_key = vs[from].key;
            comp.to_key = vs[to].key;
            comp.generation = m_net.generation();
            comp.half = l.half;
            comp.on_road = l.road;
            comp.lane = leader_lane;
            comp.building = p.building;
            comp.goal = leader_goal;
            comp.group_leader = leader_id;
            comp.speed = leader_speed;
            float sign = 1.0f;
            if (want_companions == 2u) {
                sign = (ci == 0u) ? 1.0f : -1.0f;
            } else if (comp.on_road) {
                sign = (std::fabs(leader_lane) > 0.45f) ? -1.0f : 1.0f;
            } else {
                sign = (leader_lane > 0.2f) ? -1.0f : (leader_lane < -0.2f) ? 1.0f : ((roll() & 1u) ? 1.0f : -1.0f);
            }
            comp.group_lat = sign * (2.4f + 0.8f * roll01());
            comp.group_lag = (ci == 0u) ? (0.4f + 0.7f * roll01()) : (0.8f + 0.7f * roll01());

            float ca[3], cb[3];
            streetTarget(comp, from, to, l.half, comp.on_road, cb);
            const float cshift[3] = { cb[0] - vs[to].p[0], cb[1] - vs[to].p[1], cb[2] - vs[to].p[2] };
            for (int k = 0; k < 3; ++k) ca[k] = vs[from].p[k] + cshift[k];
            const float seg_len = std::max(1.0f, dist(ca, cb));
            const float ct = std::max(0.0f, t - comp.group_lag / seg_len);
            for (int k = 0; k < 3; ++k) comp.pos[k] = ca[k] + (cb[k] - ca[k]) * ct;
            copy3(comp.target, cb);

            const float cd = dist(comp.pos, m_view.pos);
            if (unseen_only ? cd < kUnseenFt : cd < 12.0f) continue;
            if (dist(comp.pos, leader_pos) < 1.8f) continue;
            if (has_first_comp && dist(comp.pos, first_comp_pos) < 1.8f) continue;
            if (!m_net.clear(m_shape, leader_pos, comp.pos, 1.0f)) continue;
            if (!m_net.clear(m_shape, comp.pos, cb, 0.8f)) continue;

            identify(comp, key, cat, vs[from].enclosure, enclosed);
            addPerson(comp);
            if (!has_first_comp) {
                copy3(first_comp_pos, comp.pos);
                has_first_comp = true;
            }
        }
    }
    return true;
}

void LiveCrowd::refreshDoorInflow() {
    const size_t nd = m_net.doors().size();
    if (m_doorInflow.size() == nd && m_now - m_inflowS < 0.5 && m_now >= m_inflowS) return;
    m_doorInflow.assign(nd, 0u);
    m_inflowS = m_now;
    if (nd == 0u) return;
    const auto& ds = m_net.doors();
    const uint32_t gen = m_net.generation();
    for (const Person& p : m_people) {
        if (!p.going_in || p.target_door_key == 0ull) continue;
        uint32_t di = p.target_door;
        if (p.generation != gen || di >= nd || ds[di].key != p.target_door_key) {
            di = m_net.findDoor(p.target_door_key);
        }
        if (di < nd && m_doorInflow[di] < UINT16_MAX) ++m_doorInflow[di];
    }
}

// They go where their day takes them next: to work, home, or to a tavern.
void LiveCrowd::sendIn(Person& p) {
    if (p.going_in) return;
    p.going_in = true;
    ++m_goingIn;
    p.target_door = StreetNet::kNone;
    p.target_door_key = 0ull;
    if (m_danger) {
        p.goal = static_cast<uint8_t>(StreetNet::AnyDoor);
        return;
    }
    const RoutineEval now = routineAt(p.shift, p.stagger, m_clock, p.role);
    p.goal = (now.target_building >= 1u && now.target_building <= 3u) ? static_cast<uint8_t>(now.target_building - 1u)
                                                                     : static_cast<uint8_t>(StreetNet::AnyDoor);
    if (!m_net.ready() || m_net.doors().size() <= 1u) return;

    refreshDoorInflow();
    const auto& vs = m_net.vertices();
    const auto& ds = m_net.doors();
    uint16_t p_enclosure = 0u;
    uint32_t p_plat = 0u;
    const uint32_t cur_v = (p.generation == m_net.generation()) ? p.to : m_net.find(p.to_key);
    if (cur_v < vs.size()) {
        p_enclosure = vs[cur_v].enclosure;
        p_plat = vs[cur_v].platform_id;
    }

    auto pickFrom = [&](bool require_same_plat) -> uint32_t {
        uint32_t picked = StreetNet::kNone;
        float wsum = 0.0f;
        for (uint32_t di = 0; di < ds.size(); ++di) {
            const StreetNet::Door& d = ds[di];
            if (d.apron >= vs.size()) continue;
            const StreetNet::Vertex& av = vs[d.apron];
            if (av.ground != StreetNet::Ground::Good || av.count == 0u || av.enclosure != p_enclosure) continue;
            if (p.goal != StreetNet::AnyDoor && static_cast<uint8_t>(StreetNet::doorKind(d.category)) != p.goal) continue;
            if (require_same_plat && av.platform_id != p_plat) continue;
            const float d2 = dist2(av.p, p.pos);
            if (d2 > 480.0f * 480.0f) continue;
            const float d_ft = std::sqrt(d2);
            const float infl = (di < m_doorInflow.size()) ? static_cast<float>(m_doorInflow[di]) : 0.0f;
            const float inf_term = 1.0f + infl * 1.5f;
            const float dist_term = d_ft / 180.0f;
            const float w = 1.0f / (inf_term * inf_term * (1.0f + dist_term * dist_term));
            wsum += w;
            if (static_cast<float>(personRoll(p) & 0xFFFFu) / 65536.0f * wsum < w) picked = di;
        }
        return picked;
    };

    uint32_t picked_di = pickFrom(true);
    if (picked_di == StreetNet::kNone) picked_di = pickFrom(false);
    if (picked_di != StreetNet::kNone) {
        p.target_door = picked_di;
        p.target_door_key = ds[picked_di].key;
        if (picked_di < m_doorInflow.size() && m_doorInflow[picked_di] < UINT16_MAX) ++m_doorInflow[picked_di];
    }
}

void LiveCrowd::freeSlot(Person& p) {
    if (p.slot != 0xFFu && p.to < m_slots.size() && p.generation == m_slotGeneration) {
        m_slots[p.to] = static_cast<uint8_t>(m_slots[p.to] & ~(1u << p.slot));
    }
    p.slot = 0xFFu;
}

void LiveCrowd::dropPerson(uint32_t i) {
    freeSlot(m_people[i]);
    if (m_people[i].going_in && m_goingIn > 0u) --m_goingIn;
    m_people[i] = m_people.back();
    m_people.pop_back();
    m_inst[i] = m_inst.back();
    m_inst.pop_back();
}

void LiveCrowd::settleSlots() {
    m_slotGeneration = m_net.generation();
    m_slots.assign(m_net.vertices().size(), 0u);
    for (Person& p : m_people) {
        if (p.slot == 0xFFu) continue;
        p.from = m_net.find(p.from_key);
        p.to = m_net.find(p.to_key);
        p.target_door = (p.target_door_key != 0ull) ? m_net.findDoor(p.target_door_key) : StreetNet::kNone;
        p.generation = m_net.generation();
        if (p.to != StreetNet::kNone && !(m_slots[p.to] & (1u << p.slot))) m_slots[p.to] = static_cast<uint8_t>(m_slots[p.to] | (1u << p.slot));
        else p.slot = 0xFFu;
    }
    m_doorInflow.clear();
    m_inflowS = -1.0e30;
    refreshDoorInflow();
}

// Keeps the number of people outdoors, and how many of them are close by, where they should be.
void LiveCrowd::direct() {
    if (!m_net.ready()) return;
    const float dt = m_dt;

    uint32_t military = 0;
    for (const auto& b : m_net.blocks()) military += b.info.is_military ? 1u : 0u;
    const uint32_t by_day = m_forced ? m_forced : outdoorsByDay(m_city, static_cast<uint32_t>(m_net.blocks().size()), military, m_setup.density);
    const float room = m_picks.street_ft / 9.0f + static_cast<float>(m_picks.groups) * 2.0f;
    float want = std::min({ static_cast<float>(by_day), room, static_cast<float>(kMaxPeople) });
    want *= shareAt(m_clock.hour_24, m_clock.is_night, m_setup.night);
    const uint32_t wx = m_city.wx_condition;
    if (wx == 1u || wx == 2u || wx == 6u || wx == 9u) want *= 0.6f;
    m_want = m_danger ? 0u : static_cast<uint32_t>(want + 0.5f);

    if (!m_shown) {
        // An arrival: nothing has been drawn yet, so people may simply be there.
        if (!m_net.grounded() && m_now - m_arrivedS < 4.0) return;
        int tries = 0;
        for (int n = 0; n < 60 && m_people.size() < m_want && tries < 200; ++tries) {
            if (addOnStreet(false)) ++n;
        }
        if (m_people.size() >= m_want || tries >= 200 || m_picks.links <= 0.0f) m_shown = true;
        return;
    }

    const uint32_t total = static_cast<uint32_t>(m_people.size());
    const uint32_t staying = total - std::min(total, m_goingIn);
    const float pace = std::sqrt(dot(m_velocity, m_velocity));
    if (total < m_want) {
        uint32_t missing = m_want - total;
        for (int n = 0; n < (pace > 40.0f ? 24 : 2) && missing > 0u; ++n) {
            const size_t before = m_people.size();
            if (addOnStreet(true)) {
                const uint32_t added = static_cast<uint32_t>(m_people.size() - before);
                missing = (added < missing) ? (missing - added) : 0u;
            }
        }
        m_doorCredit = std::min(4.0, m_doorCredit + dt * std::max(1.0f, static_cast<float>(m_want) / 30.0f));
        for (int n = 0; n < 6 && missing > 0u && m_doorCredit >= 1.0; ++n) {
            const uint32_t d = pickDoor();
            if (d == StreetNet::kNone) break;
            if (d >= m_doorFree.size() || m_doorFree[d] > m_now) continue;
            const size_t before = m_people.size();
            if (!addAtDoor(d)) continue;
            const uint32_t added = static_cast<uint32_t>(m_people.size() - before);
            m_doorCredit = std::max(0.0, m_doorCredit - static_cast<double>(added));
            missing = (added < missing) ? (missing - added) : 0u;
        }
    } else if (staying > m_want && total > 0u) {
        // Too many: they go home, over some twenty seconds.
        m_moveCredit = std::min(40.0, m_moveCredit + dt * (1.0 + static_cast<double>(staying - m_want) / 10.0));
        for (; m_moveCredit >= 1.0; m_moveCredit -= 1.0) {
            Person& p = m_people[roll() % total];
            if (p.going_in) continue;
            sendIn(p);
            if (!p.paused) p.wait_until = std::min(p.wait_until, m_now);
        }
    }

    if (m_now - m_directS < 0.25 && m_now >= m_directS) return;
    m_directS = m_now;
    if (total < 20u || m_danger || m_picks.links <= 0.0f) return;
    uint32_t inner = 0;
    for (const Person& p : m_people) inner += dist2(p.pos, m_view.pos) < kInnerFt * kInnerFt ? 1u : 0u;
    m_inner = inner;
    const float ought = static_cast<float>(total) * m_picks.inner / m_picks.links;
    const bool thin = static_cast<float>(inner) < ought * 0.88f;
    const bool thick = static_cast<float>(inner) > ought * 1.25f + 4.0f;
    if (!thin && !thick) return;
    const int moves = 1 + static_cast<int>(std::fabs(ought - static_cast<float>(inner)) / 60.0f);
    for (int n = 0, tries = 0; n < moves && tries < moves * 6; ++tries) {
        Person& p = m_people[roll() % total];
        if (p.going_in || p.paused || (dist2(p.pos, m_view.pos) < kInnerFt * kInnerFt) != thick) continue;
        sendIn(p);
        ++n;
    }
}

// ---------------------------------------------------------------- Walking

void LiveCrowd::streetTarget(const Person& p, uint32_t from, uint32_t to, float half, bool is_road, float out[3]) const {
    const auto& a = m_net.vertices()[from];
    const auto& b = m_net.vertices()[to];
    float d[3] = { b.p[0] - a.p[0], b.p[1] - a.p[1], b.p[2] - a.p[2] }, u[3], right[3];
    m_shape.up(b.p, u);
    cross(d, u, right);
    copy3(out, b.p);
    if (!normalize(right)) return;
    float offset = 0.0f;
    if (a.is_gate || b.is_gate) {
        // Gate portals: suppress group lateral spread and file cleanly down the middle.
        const float raw = std::min(half, 1.5f) * (p.lane * 0.55f);
        offset = std::clamp(raw, -0.8f, 0.8f);
    } else if (is_road) {
        // Paved game roads: two-way flow across the full right-hand side.
        const float raw = half * (0.12f + 0.80f * std::fabs(p.lane)) + p.group_lat;
        offset = std::clamp(raw, 0.05f * half, 0.95f * half);
    } else {
        // Open desire-paths, frontages, plazas and decks: two-sided bell-curve spread.
        const float raw = half * (p.lane * 0.85f) + p.group_lat;
        offset = std::clamp(raw, -0.95f * half, 0.95f * half);
    }
    for (int c = 0; c < 3; ++c) out[c] += right[c] * offset;
}

void LiveCrowd::walkTo(Person& p, const float target[3], const Viewer*) {
    float t[3];
    copy3(t, target);
    copy3(p.target, t);
    nextPiece(p);
}

void LiveCrowd::nextPiece(Person& p) {
    float d[3] = { p.target[0] - p.pos[0], p.target[1] - p.pos[1], p.target[2] - p.pos[2] };
    const float len = std::sqrt(dot(d, d));
    copy3(p.p0, p.pos);
    m_shape.up(p.pos, p.up);
    p.t0 = m_now;
    p.moving = true;
    if (len < 0.05f) {
        p.vel[0] = p.vel[1] = p.vel[2] = 0.0f;
        p.t1 = m_now;
        return;
    }
    const float speed = p.speed * ((m_danger && p.going_in) ? 1.7f : 1.0f);
    const bool ramp_act = (p.act == Person::Act::EnteringRamp || p.act == Person::Act::EmergingRamp);
    const bool stepwise = p.near && p.act != Person::Act::Entering && p.act != Person::Act::Emerging;
    const float step_len = ramp_act ? 5.0f : 9.0f;
    const float piece = (stepwise && len > (step_len + 2.0f)) ? step_len : len;
    float q[3];
    for (int c = 0; c < 3; ++c) q[c] = p.pos[c] + d[c] * piece / len;
    const bool ramp_end = (p.act == Person::Act::EnteringRamp && piece >= len - 0.01f);
    if (stepwise && !ramp_end && m_steps > 0u) {
        --m_steps;
        const double here = m_shape.altitude(p.pos);
        const auto& vs = m_net.vertices();
        const bool apron_leg = p.generation == m_net.generation() &&
                               ((p.from < vs.size() && vs[p.from].place == StreetNet::Place::Apron) ||
                                (p.to < vs.size() && vs[p.to].place == StreetNet::Place::Apron));
        const double max_step_dz = (apron_leg || ramp_act) ? std::min(18.0, 8.5 + 1.2 * piece) : (1.5 + 0.8 * piece);
        OsmSurfaceSample ss = {};
        if (osm_world_surface_sample(q, static_cast<float>(m_shape.altitude(q)), 0u, &ss) != 0u && ss.has_surface != 0u &&
            std::isfinite(ss.alt_msl) && dryGround(ss) && std::fabs(ss.alt_msl - here) <= max_step_dz) {
            float g[3];
            m_shape.atAltitude(q, ss.alt_msl, g);
            copy3(q, g);
            p.stuck = 0;
        } else if (p.stuck < 2u && p.act == Person::Act::Street && p.from != p.to && p.from < m_net.vertices().size() &&
                   p.generation == m_net.generation()) {
            // A ditch, a ledge or water: turn round.
            ++p.stuck;
            std::swap(p.from, p.to);
            std::swap(p.from_key, p.to_key);
            streetTarget(p, p.from, p.to, p.half, p.on_road, p.target);
            for (int c = 0; c < 3; ++c) d[c] = p.target[c] - p.pos[c];
            const float back = std::sqrt(dot(d, d));
            const float step = std::min(back, 9.0f);
            for (int c = 0; c < 3; ++c) q[c] = p.pos[c] + d[c] * (back > 0.05f ? step / back : 0.0f);
        }
    }
    const float leg = dist(q, p.pos);
    const float secs = std::max(0.05f, leg / std::max(0.5f, speed));
    for (int c = 0; c < 3; ++c) p.vel[c] = (q[c] - p.pos[c]) / secs;
    p.t1 = m_now + secs;
    float f[3] = { p.vel[0], p.vel[1], p.vel[2] };
    flatten(f, p.up);
    if (normalize(f)) {
        copy3(p.face, f);
        p.turning = true;
    }
}

void LiveCrowd::stand(Person& p, double seconds) {
    p.moving = false;
    p.vel[0] = p.vel[1] = p.vel[2] = 0.0f;
    p.wait_until = m_now + seconds;
}

bool LiveCrowd::resolve(Person& p) {
    if (p.generation != m_net.generation()) {
        p.from = m_net.find(p.from_key);
        p.to = m_net.find(p.to_key);
        p.target_door = (p.target_door_key != 0ull) ? m_net.findDoor(p.target_door_key) : StreetNet::kNone;
        p.generation = m_net.generation();
    }
    return p.to != StreetNet::kNone && m_net.vertices()[p.to].ground == StreetNet::Ground::Good;
}

void LiveCrowd::nextStep(uint32_t i) {
    Person& p = m_people[i];
    using Act = Person::Act;
    if (p.act == Act::EnteringRamp) {
        p.act = Act::Entering;
        p.has_door_end = false;
        walkTo(p, p.door_end, nullptr);
        setState(i, m_danger ? NpcState::Run : NpcState::Walk);
        return;
    }
    if (p.act == Act::Entering) {
        if (p.building == m_open && m_open != 0u) ++m_arrivals;
        m_gone.push_back(i);
        return;
    }
    if (p.act == Act::Emerging && p.has_door_end) {
        p.act = Act::EmergingRamp;
        p.has_door_end = false;
        walkTo(p, p.door_end, nullptr);
        setState(i, (m_danger && p.going_in) ? NpcState::Run : NpcState::Walk);
        return;
    }
    if (p.act == Act::ToGroup) {
        p.act = Act::Standing;
        double dur = 8.0 + 40.0 * static_cast<double>(personRoll(p) % 1000u) / 1000.0;
        if (p.group_leader != 0u) {
            const Person* ldr = findActor(p.group_leader);
            if (ldr && ldr->act == Act::Standing && ldr->to == p.to && ldr->wait_until > m_now + 1.0) {
                dur = (ldr->wait_until - m_now) + 0.5;
            }
        }
        stand(p, dur);
        setState(i, NpcState::Idle);
        float c[3];
        if (p.generation == m_net.generation() && m_net.gatherCenter(m_shape, p.to, c)) {
            float f[3] = { c[0] - p.pos[0], c[1] - p.pos[1], c[2] - p.pos[2] };
            flatten(f, p.up);
            if (normalize(f)) {
                copy3(p.face, f);
                p.turning = true;
            }
        }
        return;
    }
    const bool was_standing = (p.act == Act::Standing);
    if (was_standing) freeSlot(p);
    p.act = Act::Street;

    if (!resolve(p)) {
        if (p.group_leader != 0u) {
            p.group_leader = 0u;
            p.group_lat = 0.0f;
            p.group_lag = 0.0f;
        }
        // The place they were going to is gone. Find the street again.
        uint32_t v = StreetNet::kNone;
        if (m_attached < 2u) {
            ++m_attached;
            v = m_net.nearestGood(m_shape, p.pos, 220.0f);
        }
        if (v == StreetNet::kNone) {
            p.act = Act::Standing;
            stand(p, 1.5 + static_cast<double>(personRoll(p) % 100u) * 0.01);
            setState(i, NpcState::Idle);
            return;
        }
        p.from = p.to = v;
        p.from_key = p.to_key = m_net.vertices()[v].key;
        walkTo(p, m_net.vertices()[v].p, nullptr);
        setState(i, (m_danger && p.going_in) ? NpcState::Run : NpcState::Walk);
        return;
    }

    const auto& vs = m_net.vertices();
    const auto& ls = m_net.links();
    const StreetNet::Vertex& v = vs[p.to];
    uint32_t next = StreetNet::kNone;
    float half = 2.5f;
    bool next_on_road = false;

    if (p.group_leader != 0u) {
        const Person* ldr = findActor(p.group_leader);
        if (!ldr || ldr->paused || ldr->act == Act::Entering || ldr->act == Act::EnteringRamp || m_danger || dist(p.pos, ldr->pos) > 14.0f) {
            p.group_leader = 0u;
            p.group_lat = 0.0f;
            p.group_lag = 0.0f;
        } else if (!was_standing &&
                   (ldr->act == Act::ToGroup || ldr->act == Act::Standing) &&
                   ldr->to == p.to && ldr->slot != 0xFFu &&
                   p.to < m_slots.size() && (m_slots[p.to] & 0x0Fu) != 0x0Fu) {
            float c[3];
            if (m_net.gatherCenter(m_shape, p.to, c)) {
                uint32_t s = personRoll(p) % kGroupSlots;
                while (m_slots[p.to] & (1u << s)) s = (s + 1u) % kGroupSlots;
                m_slots[p.to] = static_cast<uint8_t>(m_slots[p.to] | (1u << s));
                m_slotGeneration = m_net.generation();
                p.slot = static_cast<uint8_t>(s);
                float e[3], n[3], u[3], q[3];
                m_shape.compass(c, e, n, u);
                const float ang = 0.785f + static_cast<float>(s) * 1.5708f + (static_cast<float>(personRoll(p) % 100u) * 0.01f - 0.5f) * 0.5f;
                const float rad = 2.8f + 1.0f * static_cast<float>(personRoll(p) % 100u) * 0.01f;
                for (int k = 0; k < 3; ++k) q[k] = c[k] + (e[k] * std::cos(ang) + n[k] * std::sin(ang)) * rad;
                p.act = Act::ToGroup;
                walkTo(p, q, nullptr);
                setState(i, NpcState::Walk);
                return;
            }
        } else if (ldr->act == Act::Street && ldr->generation == m_net.generation() &&
                   ldr->to != StreetNet::kNone && ldr->to != p.to) {
            for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                if (ls[l].to == ldr->to && m_net.usable(p.to, ls[l])) {
                    if (p.going_in && !ldr->going_in) {
                        p.group_leader = 0u;
                        p.group_lat = 0.0f;
                        p.group_lag = 0.0f;
                    } else {
                        next = ls[l].to;
                        half = ls[l].half;
                        next_on_road = ls[l].road;
                        p.speed = ldr->speed;
                        p.lane = ldr->lane;
                        if (ldr->going_in) {
                            if (!p.going_in) {
                                p.going_in = true;
                                ++m_goingIn;
                                if (ldr->target_door < m_doorInflow.size() && m_doorInflow[ldr->target_door] < UINT16_MAX) {
                                    ++m_doorInflow[ldr->target_door];
                                }
                            }
                            p.goal = ldr->goal;
                            p.target_door = ldr->target_door;
                            p.target_door_key = ldr->target_door_key;
                        }
                    }
                    break;
                }
            }
        } else if (ldr->act == Act::Street && ldr->moving && ldr->generation == m_net.generation() &&
                   ldr->to == p.to && !p.going_in) {
            stand(p, 0.25);
            p.act = Act::Street;
            setState(i, NpcState::Idle);
            return;
        } else if (was_standing && ldr->act == Act::Standing) {
            p.group_leader = 0u;
            p.group_lat = 0.0f;
            p.group_lag = 0.0f;
        }
    }

    if (p.going_in) {
        if (m_danger) {
            p.target_door = StreetNet::kNone;
            p.target_door_key = 0ull;
            p.goal = StreetNet::AnyDoor;
        } else if (v.door_ft[p.goal] > 700.0f) {
            p.goal = StreetNet::AnyDoor;
        }
        auto enterDoor = [&](const StreetNet::Door& d) {
            p.group_leader = 0u;
            p.group_lat = 0.0f;
            p.group_lag = 0.0f;
            p.building = d.building;
            if (d.has_threshold) {
                p.act = Act::EnteringRamp;
                copy3(p.door_end, d.inside);
                p.has_door_end = true;
                walkTo(p, d.threshold, nullptr);
            } else {
                p.act = Act::Entering;
                p.has_door_end = false;
                walkTo(p, d.inside, nullptr);
            }
            setState(i, m_danger ? NpcState::Run : NpcState::Walk);
        };
        const bool has_target_door = (p.target_door != StreetNet::kNone && p.target_door < m_net.doors().size());
        if (has_target_door) {
            if (p.to == m_net.doors()[p.target_door].apron) {
                enterDoor(m_net.doors()[p.target_door]);
                return;
            }
        } else if (v.door != StreetNet::kNone && v.door_ft[p.goal] == 0.0f) {
            enterDoor(m_net.doors()[v.door]);
            return;
        }
        if (next == StreetNet::kNone && has_target_door) {
            const uint32_t tap = m_net.doors()[p.target_door].apron;
            if (tap < vs.size() && vs[tap].ground == StreetNet::Ground::Good) {
                for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                    if (ls[l].to == tap && m_net.usable(p.to, ls[l])) {
                        next = tap;
                        half = ls[l].half;
                        next_on_road = ls[l].road;
                        break;
                    }
                }
                if (next == StreetNet::kNone) {
                    const float cur_d = dist(v.p, vs[tap].p);
                    float best_nd = 1.0e29f;
                    for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                        if (ls[l].to == p.from || !m_net.usable(p.to, ls[l])) continue;
                        const StreetNet::Vertex& o = vs[ls[l].to];
                        if (o.door_ft[StreetNet::AnyDoor] >= 1.0e20f) continue;
                        const float nd = dist(o.p, vs[tap].p);
                        if (nd < cur_d - 2.0f && nd < best_nd) best_nd = nd;
                    }
                    if (best_nd < 1.0e20f) {
                        float wsum = 0.0f;
                        for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                            if (ls[l].to == p.from || !m_net.usable(p.to, ls[l])) continue;
                            const StreetNet::Vertex& o = vs[ls[l].to];
                            if (o.door_ft[StreetNet::AnyDoor] >= 1.0e20f) continue;
                            const float nd = dist(o.p, vs[tap].p);
                            if (nd >= cur_d - 2.0f || nd > best_nd + 16.0f) continue;
                            const float w = best_nd + 20.0f - nd;
                            wsum += w;
                            if (static_cast<float>(personRoll(p) & 0xFFFFu) / 65536.0f * wsum < w) {
                                next = ls[l].to;
                                half = ls[l].half;
                                next_on_road = ls[l].road;
                            }
                        }
                    }
                }
            }
            if (next == StreetNet::kNone) {
                p.target_door = StreetNet::kNone;
                p.target_door_key = 0ull;
                if (v.door != StreetNet::kNone && v.door_ft[p.goal] == 0.0f) {
                    enterDoor(m_net.doors()[v.door]);
                    return;
                }
            }
        }
        if (next == StreetNet::kNone) {
            float best_ft = 1.0e29f;
            for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                if (!m_net.usable(p.to, ls[l])) continue;
                const float dft = vs[ls[l].to].door_ft[p.goal];
                if (dft < best_ft) best_ft = dft;
            }
            if (best_ft < 1.0e20f && best_ft < v.door_ft[p.goal] - 1.0f) {
                float wsum = 0.0f;
                for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                    if (!m_net.usable(p.to, ls[l])) continue;
                    const float dft = vs[ls[l].to].door_ft[p.goal];
                    if (dft >= v.door_ft[p.goal] - 1.0f || dft > best_ft + 12.0f) continue;
                    const float w = best_ft + 16.0f - dft;
                    wsum += w;
                    if (static_cast<float>(personRoll(p) & 0xFFFFu) / 65536.0f * wsum < w) {
                        next = ls[l].to;
                        half = ls[l].half;
                        next_on_road = ls[l].road;
                    }
                }
            }
            if (next == StreetNet::kNone) {
                next = v.to_door[p.goal];
                if (next != StreetNet::kNone) {
                    for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                        if (ls[l].to == next) {
                            half = ls[l].half;
                            next_on_road = ls[l].road;
                            break;
                        }
                    }
                }
            }
            if (next == StreetNet::kNone && m_danger) {
                p.act = Act::Standing;
                stand(p, 4.0);
                setState(i, NpcState::Cower);
                return;
            }
        }
    } else if (next == StreetNet::kNone && v.gather != 0xFFu && p.to < m_slots.size() && (m_slots[p.to] & 0x0Fu) != 0x0Fu) {
        uint32_t chance = 4u;
        if (v.place == StreetNet::Place::Plaza) chance = 40u;
        else if (v.place == StreetNet::Place::Frontage) chance = 20u;
        else if (v.place == StreetNet::Place::Deck) chance = 8u;
        else if (v.place == StreetNet::Place::Apron) {
            const bool tavern = v.door != StreetNet::kNone && m_net.doors()[v.door].category == CityBuildingCategory::TavernLeisure;
            chance = tavern ? 50u : 18u;
        }
        if (m_slots[p.to] != 0u) chance += chance / 2u; // company draws company
        float c[3];
        if (personRoll(p) % 100u < chance && m_net.gatherCenter(m_shape, p.to, c)) {
            uint32_t s = personRoll(p) % kGroupSlots;
            while (m_slots[p.to] & (1u << s)) s = (s + 1u) % kGroupSlots;
            m_slots[p.to] = static_cast<uint8_t>(m_slots[p.to] | (1u << s));
            m_slotGeneration = m_net.generation();
            p.slot = static_cast<uint8_t>(s);
            float e[3], n[3], u[3], q[3];
            m_shape.compass(c, e, n, u);
            const float ang = 0.785f + static_cast<float>(s) * 1.5708f + (static_cast<float>(personRoll(p) % 100u) * 0.01f - 0.5f) * 0.5f;
            const float rad = 2.8f + 1.0f * static_cast<float>(personRoll(p) % 100u) * 0.01f;
            for (int k = 0; k < 3; ++k) q[k] = c[k] + (e[k] * std::cos(ang) + n[k] * std::sin(ang)) * rad;
            p.act = Act::ToGroup;
            walkTo(p, q, nullptr);
            setState(i, NpcState::Walk);
            return;
        }
    }

    if (next == StreetNet::kNone) {
        float dir[3] = { p.face[0], p.face[1], p.face[2] };
        bool has_non_deck = false;
        for (uint32_t l = v.first; l < v.first + v.count; ++l) {
            if (!m_net.usable(p.to, ls[l])) continue;
            if (vs[ls[l].to].place != StreetNet::Place::Deck) {
                has_non_deck = true;
                break;
            }
        }
        float sum = 0.0f;
        for (int pass = 0; pass < 2 && next == StreetNet::kNone; ++pass) {
            // First any way but the one they came from, then that one too.
            for (uint32_t l = v.first; l < v.first + v.count; ++l) {
                if (!m_net.usable(p.to, ls[l]) || (pass == 0 && ls[l].to == p.from)) continue;
                const auto& o = vs[ls[l].to];
                float w[3] = { o.p[0] - v.p[0], o.p[1] - v.p[1], o.p[2] - v.p[2] };
                normalize(w);
                float weight = (0.2f + std::max(0.0f, dot(w, dir))) * falloff(dist(o.p, m_view.pos));
                if (o.place == StreetNet::Place::Apron) weight *= 0.5f;
                else if (o.place == StreetNet::Place::Plaza) weight *= 1.5f;
                else if (o.place == StreetNet::Place::Frontage) weight *= 1.2f;
                else if (o.place == StreetNet::Place::Deck && !o.on_empty_deck && has_non_deck) weight *= 0.15f;
                sum += weight;
                if (static_cast<float>(personRoll(p) & 0xFFFFu) / 65536.0f * sum < weight) {
                    next = ls[l].to;
                    half = ls[l].half;
                    next_on_road = ls[l].road;
                }
            }
        }
    }
    if (next == StreetNet::kNone) {
        p.act = Act::Standing;
        stand(p, 6.0 + static_cast<double>(personRoll(p) % 100u) * 0.1);
        setState(i, NpcState::Idle);
        return;
    }
    p.from = p.to;
    p.from_key = p.to_key;
    p.to = next;
    p.to_key = vs[next].key;
    p.half = half;
    p.on_road = next_on_road;
    if (!p.on_road && p.group_leader == 0u) {
        const float drift = (static_cast<float>(personRoll(p) & 0xFFFFu) / 65536.0f - 0.5f) * 0.35f;
        p.lane = std::clamp(p.lane + drift, -0.95f, 0.95f);
    }
    float t[3];
    streetTarget(p, p.from, p.to, half, p.on_road, t);
    walkTo(p, t, nullptr);
    setState(i, (m_danger && p.going_in) ? NpcState::Run : NpcState::Walk);
}

// ---------------------------------------------------------------- Looks

void LiveCrowd::setState(uint32_t i, NpcState st) {
    Person& p = m_people[i];
    OsmActorInstance& in = m_inst[i];
    const float v = p.moving ? std::sqrt(dot(p.vel, p.vel)) : 0.0f;
    p.phase_rate = CrowdSim::phaseRate(st, v);
    const uint32_t c = clip(st);
    if (in.clip_a != c) {
        if (p.near) {
            in.clip_b = in.clip_a;
            in.phase_b = in.phase_a;
            in.blend = 1.0f;
        } else {
            in.clip_b = c;
            in.blend = 0.0f;
        }
        in.clip_a = c;
        if (st == NpcState::Salute) in.phase_a = 0.0f;
    }
    p.state = st;
    in.prop_mesh = (p.near && m_setup.props) ? m_setup.props->meshFor(PropCache::propKindFor(p.package, p.role, st)) : 0u;
    if (st == NpcState::TalkGesture) in.flags |= OSM_ACTOR_TALKING;
    else in.flags &= ~static_cast<uint32_t>(OSM_ACTOR_TALKING);
}

void LiveCrowd::orient(uint32_t i) {
    const Person& p = m_people[i];
    composeActorXform(p.pos, p.fwd, p.up, p.scale, m_inst[i].xform);
}

// What needs no doing every frame, for each person once in sixteen.
void LiveCrowd::slowTurn(uint32_t i) {
    Person& p = m_people[i];
    OsmActorInstance& in = m_inst[i];
    const float d = m_view.valid ? dist(p.pos, m_view.pos) : 1.0e9f;
    if (d > kGoneFt) {
        m_gone.push_back(i);
        return;
    }
    const uint32_t lod = (d < 80.0f) ? OSM_ACTOR_LOD_NEAR : (d < 280.0f) ? OSM_ACTOR_LOD_MID : OSM_ACTOR_LOD_FAR;
    in.flags = (in.flags & ~static_cast<uint32_t>(OSM_ACTOR_LOD_NEAR | OSM_ACTOR_LOD_MID | OSM_ACTOR_LOD_FAR | OSM_ACTOR_CAST_SHADOW)) |
               lod | (m_setup.shadows ? static_cast<uint32_t>(OSM_ACTOR_CAST_SHADOW) : 0u);
    const bool near = d < (p.near ? kNearFt + 30.0f : kNearFt);
    if (near != p.near) {
        p.near = near;
        if (near && p.moving) nextPiece(p);
        if (!near) {
            in.head_yaw = 0.0f;
            in.blend = 0.0f;
            in.flags &= ~static_cast<uint32_t>(OSM_ACTOR_NO_COLLIDE);
        }
        setState(i, p.state);
    }
    if (!p.going_in && !p.paused && m_now > p.stay_until) {
        sendIn(p);
    }
    // Two or more who stand together talk in turns.
    if (p.act == Person::Act::Standing && p.slot != 0xFFu && !p.paused && !m_danger && p.state != NpcState::Salute) {
        const uint8_t taken = (p.to < m_slots.size() && p.generation == m_slotGeneration) ? static_cast<uint8_t>(m_slots[p.to] & 0x0Fu) : 0u;
        uint32_t count = 0, rank = 0;
        for (uint32_t s = 0; s < kGroupSlots; ++s) {
            if (!(taken & (1u << s))) continue;
            if (s < p.slot) ++rank;
            ++count;
        }
        NpcState want = NpcState::Idle;
        if (count >= 2u) {
            const uint32_t turn = static_cast<uint32_t>(std::fmod(m_now, 1.0e6) / kTurnS + static_cast<double>(p.to_key & 7u));
            const bool speaks = (turn % count) == rank;
            want = speaks ? NpcState::TalkGesture : NpcState::TalkNod;
            if (speaks && turn != p.last_turn && d < 60.0f && m_banter.size() < 4u) {
                for (const Person& o : m_people) {
                    if (&o == &p || o.slot == 0xFFu || o.to_key != p.to_key) continue;
                    BanterEvent ev;
                    ev.speaker_actor_id = p.actor_id;
                    ev.partner_actor_id = o.actor_id;
                    ev.partner_slot_idx = o.person_id;
                    ev.tie_kind = (o.building == p.building && p.building != 0u) ? TieKind::Household : TieKind::Friend;
                    ev.active_package = p.package;
                    ev.room_or_domain = static_cast<uint32_t>(p.to_key & 0xFFFFFFu);
                    copy3(ev.pos, p.pos);
                    ev.frame_kind = OSM_FRAME_WORLD;
                    m_banter.push_back(std::move(ev));
                    break;
                }
            }
            p.last_turn = turn;
        }
        if (want != p.state) setState(i, want);
    }
}

// The people close by: they turn smoothly, step aside, look up, and stop when spoken to.
void LiveCrowd::nearTurn() {
    m_hashHead.assign(kHashSize, -1);
    m_hashNext.resize(m_near.size());
    auto cell = [](float v) { return static_cast<int32_t>(std::floor(v / kHashFt)); };
    auto bucket = [](int32_t x, int32_t y, int32_t z) {
        return (static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^ static_cast<uint32_t>(z) * 83492791u) & (kHashSize - 1u);
    };
    for (uint32_t n = 0; n < m_near.size(); ++n) {
        const float* q = m_people[m_near[n]].pos;
        const uint32_t b = bucket(cell(q[0]), cell(q[1]), cell(q[2]));
        m_hashNext[n] = m_hashHead[b];
        m_hashHead[b] = static_cast<int32_t>(n);
    }

    for (uint32_t n = 0; n < m_near.size(); ++n) {
        const uint32_t i = m_near[n];
        Person& p = m_people[i];
        OsmActorInstance& in = m_inst[i];
        const float pd = dist(p.pos, m_view.pos);

        const bool talking_to = m_dialogue != 0u && p.actor_id == m_dialogue && !m_danger;
        if (talking_to != p.paused) {
            p.paused = talking_to;
            if (talking_to) {
                p.moving = false;
                p.vel[0] = p.vel[1] = p.vel[2] = 0.0f;
                setState(i, NpcState::Idle);
            } else if (p.act != Person::Act::Standing) {
                walkTo(p, p.target, nullptr);
                setState(i, NpcState::Walk);
            }
        }
        float to_view[3] = { m_view.pos[0] - p.pos[0], m_view.pos[1] - p.pos[1], m_view.pos[2] - p.pos[2] };
        flatten(to_view, p.up);
        float right[3];
        cross(p.fwd, p.up, right);
        if (p.paused && m_view.on_foot) {
            float f[3] = { to_view[0], to_view[1], to_view[2] };
            if (normalize(f)) {
                copy3(p.face, f);
                p.turning = true;
            }
        }

        if (p.group_leader != 0u && ((m_dialogue != 0u && p.group_leader == m_dialogue) || m_danger)) {
            p.group_leader = 0u;
            p.group_lat = 0.0f;
            p.group_lag = 0.0f;
        }

        float aside = 0.0f;
        bool in_way = false;
        const Person* near_leader = nullptr;
        if (p.moving) {
            const int32_t c[3] = { cell(p.pos[0]), cell(p.pos[1]), cell(p.pos[2]) };
            int seen = 0;
            for (int x = -1; x <= 1 && seen < 6; ++x) {
                for (int y = -1; y <= 1 && seen < 6; ++y) {
                    for (int z = -1; z <= 1 && seen < 6; ++z) {
                        for (int32_t o = m_hashHead[bucket(c[0] + x, c[1] + y, c[2] + z)]; o >= 0 && seen < 6; o = m_hashNext[static_cast<size_t>(o)]) {
                            if (static_cast<uint32_t>(o) == n) continue;
                            const Person& q = m_people[m_near[static_cast<size_t>(o)]];
                            if (p.group_leader != 0u && q.actor_id == p.group_leader) near_leader = &q;
                            const float r[3] = { q.pos[0] - p.pos[0], q.pos[1] - p.pos[1], q.pos[2] - p.pos[2] };
                            const float ahead = dot(r, p.fwd);
                            const float beside = dot(r, right) + q.side * dot(q.fwd, p.fwd) - p.side;
                            if (ahead < -0.5f || ahead > 6.0f || std::fabs(beside) > 2.4f || std::fabs(dot(r, p.up)) > 5.0f) continue;
                            ++seen;
                            const float away = (std::fabs(beside) < 0.15f) ? 1.0f : (beside > 0.0f ? -1.0f : 1.0f);
                            aside += away * (2.4f - std::fabs(beside));
                        }
                    }
                }
            }
        }
        if (m_view.on_foot && pd < 11.0f) {
            const float ahead = dot(to_view, p.fwd);
            const float beside = dot(to_view, right) - p.side;
            if (p.moving && ahead > -1.0f && ahead < 10.0f && std::fabs(beside) < 2.8f) {
                aside += (beside > 0.0f ? -1.0f : 1.0f) * (3.0f - std::fabs(beside)) * 1.5f;
                in_way = true;
            }
            if (pd < 2.8f) in.flags |= OSM_ACTOR_NO_COLLIDE;
            else in.flags &= ~static_cast<uint32_t>(OSM_ACTOR_NO_COLLIDE);
        } else {
            in.flags &= ~static_cast<uint32_t>(OSM_ACTOR_NO_COLLIDE);
        }
        const float goal = std::max(-3.0f, std::min(3.0f, (aside == 0.0f) ? 0.0f : p.side + aside));
        const float most = (in_way ? 4.0f : 2.0f) * m_dt;
        p.side += std::max(-most, std::min(most, goal - p.side));

        if (p.role == NpcRole::Garrison && p.act == Person::Act::Standing && !p.paused && !m_danger) {
            const bool greet = m_view.on_foot && pd < 10.0f;
            if (greet && p.state != NpcState::Salute) setState(i, NpcState::Salute);
            else if (!greet && p.state == NpcState::Salute) setState(i, NpcState::Idle);
        }

        const float front = dot(to_view, p.fwd);
        float yaw = 0.0f;
        if (m_view.on_foot && pd < 18.0f && pd > 0.5f && front > 0.1f) {
            yaw = std::max(-0.65f, std::min(0.65f, std::atan2(-dot(to_view, right), front)));
        } else if (p.group_leader != 0u && p.moving && near_leader != nullptr) {
            if (near_leader->paused || near_leader->act == Person::Act::Entering || near_leader->act == Person::Act::EnteringRamp) {
                p.group_leader = 0u;
                p.group_lat = 0.0f;
                p.group_lag = 0.0f;
            } else {
                const uint32_t phase = static_cast<uint32_t>(std::fmod(m_now + static_cast<double>(p.actor_id & 31u) * 0.37, 1000.0) / 3.5);
                if ((phase + (p.actor_id & 3u)) % 3u == 0u) {
                    float to_ldr[3] = { near_leader->pos[0] - p.pos[0], near_leader->pos[1] - p.pos[1], near_leader->pos[2] - p.pos[2] };
                    flatten(to_ldr, p.up);
                    const float lf = dot(to_ldr, p.fwd);
                    const float lr = dot(to_ldr, right);
                    yaw = std::clamp(std::atan2(-lr, std::max(0.25f, lf)), -0.25f, 0.25f);
                }
            }
        }
        in.head_yaw += (yaw - in.head_yaw) * std::min(1.0f, m_dt * 8.0f);
        if (in.blend > 0.0f) in.blend = std::max(0.0f, in.blend - m_dt * 5.0f);
        for (int c = 0; c < 3; ++c) in.xform[3 + 4 * c] = p.pos[c] + right[c] * p.side;
    }
}

// ---------------------------------------------------------------- Tick

void LiveCrowd::tick(double now_s, const WorldShape& shape, const OsmCityInfo& city, uint64_t city_entity_id,
                     const LocalClock& clock, const Viewer& viewer, const Setup& setup) {
    if (!shape.valid() || !viewer.valid) return;
    const double gap = m_started ? now_s - m_now : 0.0;
    if (m_started) {
        const float moved = dist(viewer.pos, m_view.pos);
        const float pace = std::sqrt(dot(m_velocity, m_velocity));
        // A transporter, a door to somewhere else, a long pause: the picture has changed anyway.
        const bool cut = gap < 0.0 || moved > 400.0f + 3.0f * pace * static_cast<float>(std::min(gap, 2.0)) ||
                         (gap > 3.0 && moved > 100.0f);
        if (cut) {
            m_people.clear();
            m_inst.clear();
            m_near.clear();
            m_banter.clear();
            m_goingIn = 0;
            m_doorInflow.clear();
            m_inflowS = -1.0e30;
            std::fill(m_slots.begin(), m_slots.end(), static_cast<uint8_t>(0));
            m_velocity[0] = m_velocity[1] = m_velocity[2] = 0.0f;
            m_shown = false;
            m_arrivedS = now_s;
        } else if (gap > 1.0e-4) {
            const float mix = std::min(1.0f, static_cast<float>(gap) * 4.0f);
            for (int c = 0; c < 3; ++c) {
                const float v = (viewer.pos[c] - m_view.pos[c]) / static_cast<float>(gap);
                m_velocity[c] += (v - m_velocity[c]) * mix;
            }
        }
    } else {
        m_started = true;
        m_arrivedS = now_s;
    }
    m_dt = static_cast<float>(std::max(0.0, std::min(1.0, gap)));
    m_now = now_s;
    m_shape = shape;
    m_city = city;
    m_cityId = city_entity_id;
    m_clock = clock;
    m_view = viewer;
    m_setup = setup;
    {
        size_t slen = 0;
        while (slen < sizeof(city.resident_species) && city.resident_species[slen] != '\0') ++slen;
        if (slen != m_speciesRaw.size() || (slen > 0 && std::memcmp(m_speciesRaw.data(), city.resident_species, slen) != 0)) {
            m_speciesRaw.assign(city.resident_species, slen);
            m_speciesPool = parseWeightedSpecies(m_speciesRaw);
            if (!m_speciesPool.empty()) {
                for (uint32_t i = 0; i < m_people.size(); ++i) {
                    Person& p = m_people[i];
                    const std::string picked_sp = pickWeightedSpecies(m_speciesPool, m_cityId ^ static_cast<uint64_t>(p.person_id));
                    p.species = picked_sp;
                    if (m_setup.ids) {
                        const NpcIdentity id = m_setup.ids->generate(
                            m_cityId, p.person_id, nullptr,
                            picked_sp.empty() ? nullptr : picked_sp.c_str(),
                            p.outfit, m_setup.names, m_setup.species, m_city.empire_id);
                        p.scale = id.scale;
                        p.trait = id.trait;
                        m_inst[i].tint_rgba = id.accent_primary_rgba;
                        if (m_setup.archetype) m_inst[i].archetype = m_setup.archetype(id.species, p.outfit);
                        orient(i);
                    } else if (m_setup.archetype) {
                        m_inst[i].archetype = m_setup.archetype(picked_sp, p.outfit);
                    }
                }
            }
        }
    }
    ++m_frame;
    m_attached = 0;
    m_steps = 8u;
    m_gone.clear();

    const bool danger = isDanger(city);
    if (danger != m_danger) {
        m_danger = danger;
        for (uint32_t i = 0; i < m_people.size(); ++i) {
            Person& p = m_people[i];
            if (danger && p.group_leader != 0u) {
                p.group_leader = 0u;
                p.group_lat = 0.0f;
                p.group_lag = 0.0f;
            }
            if (p.going_in != danger) {
                p.going_in = danger;
                m_goingIn += danger ? 1u : 0xFFFFFFFFu;
            }
            p.target_door = StreetNet::kNone;
            p.target_door_key = 0ull;
            p.paused = false;
            if (p.act == Person::Act::Standing) {
                p.wait_until = m_now;
            } else {
                nextPiece(p);
                setState(i, danger ? NpcState::Run : NpcState::Walk);
            }
        }
    }

    // The net is built ahead of where the player is heading.
    float focus[3];
    const float pace = std::sqrt(dot(m_velocity, m_velocity));
    const float lead = std::min(1.5f, 300.0f / std::max(1.0f, pace));
    for (int c = 0; c < 3; ++c) focus[c] = viewer.pos[c] + m_velocity[c] * lead;
    WorkBudget budget = m_workUnits ? WorkBudget::units(m_workUnits) : WorkBudget::micros(m_shown ? 220u : 1200u, m_shown ? 600u : 2400u);
    const bool fresh = m_net.advance(shape, focus, now_s, budget);
    if (fresh) {
        settleSlots();
        m_doorFree.assign(m_net.doors().size(), m_now + 1.0);
    }
    if (m_net.ready()) {
        const bool off = m_picks.generation != m_net.generation() || dist2(m_picks.at, viewer.pos) > 60.0f * 60.0f;
        if (fresh || (off && m_now - m_picks.made_s > 0.1) || m_now - m_picks.made_s > 0.5 || m_now < m_picks.made_s) makePicks();
        direct();
    }

    const uint32_t count = static_cast<uint32_t>(m_people.size());
    m_near.clear();
    for (uint32_t i = 0; i < count; ++i) {
        Person& p = m_people[i];
        OsmActorInstance& in = m_inst[i];
        if (p.moving) {
            if (m_now >= p.t1) {
                const float a = static_cast<float>(p.t1 - p.t0);
                for (int c = 0; c < 3; ++c) p.pos[c] = p.p0[c] + p.vel[c] * a;
                float left[3] = { p.target[0] - p.pos[0], p.target[1] - p.pos[1], p.target[2] - p.pos[2] };
                flatten(left, p.up);
                if (dot(left, left) > kArriveFt * kArriveFt) nextPiece(p);
                else nextStep(i);
            } else {
                const float a = static_cast<float>(m_now - p.t0);
                for (int c = 0; c < 3; ++c) p.pos[c] = p.p0[c] + p.vel[c] * a;
            }
        } else if (!p.paused && m_now >= p.wait_until) {
            nextStep(i);
        }
        in.phase_a += p.phase_rate * m_dt;
        if (in.phase_a >= 1.0f) in.phase_a = (p.state == NpcState::Salute) ? 1.0f : in.phase_a - std::floor(in.phase_a);
        if (((i + m_frame) & kStaggerMask) == 0u) slowTurn(i);
        if (p.turning) {
            float s[3];
            cross(p.fwd, p.face, s);
            const float angle = std::atan2(dot(s, p.up), dot(p.fwd, p.face));
            const float step = 5.0f * m_dt;
            if (std::fabs(angle) <= step) {
                copy3(p.fwd, p.face);
                p.turning = false;
            } else {
                const float t = (angle > 0.0f) ? step : -step;
                float l[3];
                cross(p.up, p.fwd, l);
                for (int c = 0; c < 3; ++c) p.fwd[c] = p.fwd[c] * std::cos(t) + l[c] * std::sin(t);
                flatten(p.fwd, p.up);
                if (!normalize(p.fwd)) copy3(p.fwd, p.face);
            }
            orient(i);
        }
        if (p.near) {
            m_near.push_back(i);
        } else {
            in.xform[3] = p.pos[0];
            in.xform[7] = p.pos[1];
            in.xform[11] = p.pos[2];
            if (p.side != 0.0f) {
                p.side *= std::max(0.0f, 1.0f - m_dt);
                if (std::fabs(p.side) < 0.02f) p.side = 0.0f;
                float right[3];
                cross(p.fwd, p.up, right);
                for (int c = 0; c < 3; ++c) in.xform[3 + 4 * c] += right[c] * p.side;
            }
        }
    }
    nearTurn();

    if (!m_gone.empty()) {
        std::sort(m_gone.begin(), m_gone.end());
        m_gone.erase(std::unique(m_gone.begin(), m_gone.end()), m_gone.end());
        for (size_t g = m_gone.size(); g-- > 0;) dropPerson(m_gone[g]);
        m_near.clear();
        for (uint32_t i = 0; i < m_people.size(); ++i) {
            if (m_people[i].near) m_near.push_back(i);
        }
    }
}

} // namespace npc
