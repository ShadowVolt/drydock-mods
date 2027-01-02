// SPDX-License-Identifier: MIT
// The people of a city in the running game. Everybody outdoors walks the street net leg by leg: a leg has a start, a
// velocity and an end, so somebody far away costs a few multiplications a frame and a decision at each corner. Near
// the player legs are short, each step's ground is looked up, and people turn, give way, gather and talk.
// Nobody is put down or taken away where the player could see it, except in the first moment of an arrival: people
// come out of doors and go in again.
#pragma once

#include "identity.h"
#include "osm.h"
#include "prop_cache.h"
#include "routine.h"
#include "sim_clock.h"
#include "sim_crowd.h"
#include "street_net.h"
#include "world_shape.h"

#include <cstdint>
#include <string>
#include <vector>

namespace npc {

enum class NightCrowd : uint8_t { Off = 0, Low = 1, Normal = 2, High = 3 };

class LiveCrowd {
public:
    static constexpr float kNearFt = 200.0f;
    static constexpr float kUnseenFt = 1700.0f;  // the game draws people to about 1,500 ft from the camera
    static constexpr float kGoneFt = 1950.0f;
    static constexpr uint32_t kMaxPeople = 2400u;
    static constexpr uint32_t kActorBase = 0x58000000u;

    struct Viewer {
        bool valid = false;
        bool on_foot = false;        // outdoors on the world itself: people look up, greet and give way
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float look[3] = { 0.0f, 1.0f, 0.0f };
    };

    struct Setup {
        Density density = Density::Medium;
        NightCrowd night = NightCrowd::Normal;
        bool shadows = true;
        bool in_enclosure = false;
        const IdentityStore* ids = nullptr;
        const std::vector<std::string>* names = nullptr;
        const std::vector<std::string>* species = nullptr;
        const PropCache* props = nullptr;
        const std::vector<OsmClip>* clips = nullptr;
        OsmArchetype (*archetype)(const std::string& species, uint32_t outfit) = nullptr;
    };

    struct Person {
        // Read every frame.
        float p0[3] = { 0.0f, 0.0f, 0.0f };
        float vel[3] = { 0.0f, 0.0f, 0.0f };
        double t0 = 0.0;
        double t1 = 0.0;
        float side = 0.0f;           // stepped aside by this much, to the right
        float phase_rate = 0.26f;
        bool moving = false;
        bool near = false;
        bool turning = false;
        bool going_in = false;
        enum class Act : uint8_t { Emerging = 0, Street = 1, ToGroup = 2, Standing = 3, Entering = 4, EmergingRamp = 5, EnteringRamp = 6 } act = Act::Street;
        NpcState state = NpcState::Idle;
        float pos[3] = { 0.0f, 0.0f, 0.0f };
        float fwd[3] = { 0.0f, 1.0f, 0.0f };
        float face[3] = { 0.0f, 1.0f, 0.0f };
        float up[3] = { 0.0f, 0.0f, 1.0f };
        float target[3] = { 0.0f, 0.0f, 0.0f };
        float door_end[3] = { 0.0f, 0.0f, 0.0f };
        bool has_door_end = false;
        uint64_t from_key = 0, to_key = 0, door_key = 0;
        uint32_t from = UINT32_MAX, to = UINT32_MAX, generation = 0;
        uint32_t target_door = UINT32_MAX;
        uint64_t target_door_key = 0;
        float half = 2.5f;
        float lane = 0.0f;           // signed bell-curve offset [-1, 1] across corridor
        bool on_road = false;        // true when current leg is a paved game road
        uint32_t group_leader = 0;   // actor_id of walking social group leader (0 = solo or leader)
        float group_lat = 0.0f;      // companion lateral offset (ft) relative to leader lane
        float group_lag = 0.0f;      // companion fore/aft stagger (ft)
        float speed = 4.6f;
        float scale = 1.0f;
        double stay_until = 0.0;
        double wait_until = 0.0;
        uint8_t slot = 0xFFu;
        uint8_t stuck = 0;
        bool paused = false;
        bool talked = false;
        uint32_t last_turn = 0;
        uint32_t actor_id = 0;
        uint32_t person_id = 0;      // who it is: the same door gives the same people in every session
        uint32_t rng = 1;
        uint32_t outfit = 0;
        std::string species;
        NpcRole role = NpcRole::Civilian;
        PackageKind package = PackageKind::Errand;
        Trait trait = Trait::Stoic;
        OsmBuilding building = 0;
        uint8_t goal = 3;            // the kind of door they head for when they go in
        ShiftKind shift = ShiftKind::DayShift;
        float stagger = 0.0f;
    };

    void clear();
    // Another world or city: forget everybody and the streets.
    void tick(double now_s, const WorldShape& shape, const OsmCityInfo& city, uint64_t city_entity_id,
              const LocalClock& clock, const Viewer& viewer, const Setup& setup);

    const std::vector<OsmActorInstance>& instances() const { return m_shown ? m_inst : m_none; }
    const std::vector<Person>& people() const { return m_people; }
    const StreetNet& net() const { return m_net; }
    // Indices of the people within about 200 ft.
    const std::vector<uint32_t>& nearby() const { return m_near; }
    const Person* findActor(uint32_t actor_id) const;
    static bool isLiveActor(uint32_t actor_id) { return actor_id >= kActorBase && actor_id < kActorBase + 0x01000000u; }

    void setDialogueActor(uint32_t actor_id) { m_dialogue = actor_id; }
    bool routineOf(uint32_t actor_id, ActorRoutineSnapshot& out) const;
    bool popBanter(BanterEvent& out);

    // The building whose inside is being shown: who walks in there, and sending somebody out of its door.
    void setOpenBuilding(OsmBuilding b) { m_open = b; }
    uint32_t takeArrivals();
    void sendOut(OsmBuilding b);
    // The building whose door is nearest, for showing its inside before the player steps in.
    OsmBuilding nearestDoorBuilding(const float p[3], float most_ft) const;

    // People outdoors by day, before the limit of the streets there are.
    static uint32_t outdoorsByDay(const OsmCityInfo& city, uint32_t buildings, uint32_t military, Density density);
    // Share of the daytime crowd that is outdoors at an hour.
    static float shareAt(float hour, bool is_night, NightCrowd night);
    static bool isDanger(const OsmCityInfo& city);

    uint32_t wanted() const { return m_want; }
    bool settled() const { return m_shown; }
    // For measuring and tests: the size of the crowd by day instead of the one reckoned from the city.
    void forceOutdoorsByDay(uint32_t n) { m_forced = n; }
    void limitWork(uint32_t units) { m_workUnits = units; }

private:
    struct Picks {
        std::vector<float> link_sum, door_sum;
        std::vector<uint32_t> link_from, link_idx;
        float links = 0.0f, doors = 0.0f;
        float inner = 0.0f;
        float street_ft = 0.0f;
        uint32_t groups = 0;
        double made_s = -1.0e30;
        float at[3] = { 0.0f, 0.0f, 0.0f };
        uint32_t generation = 0;
    };

    void makePicks();
    float falloff(float d) const { return 1.0f / (1.0f + (d / m_spread) * (d / m_spread)); }
    bool addOnStreet(bool unseen_only);
    bool addAtDoor(uint32_t door);
    uint32_t pickDoor();
    void addPerson(const Person& p);
    void dropPerson(uint32_t i);
    void identify(Person& p, uint64_t door_key, CityBuildingCategory cat, uint16_t enclosure, bool in_enclosure);
    void direct();
    void settleSlots();
    bool resolve(Person& p);
    void nextStep(uint32_t i);
    void walkTo(Person& p, const float target[3], const Viewer* v);
    void nextPiece(Person& p);
    void streetTarget(const Person& p, uint32_t from, uint32_t to, float half, bool is_road, float out[3]) const;
    void stand(Person& p, double seconds);
    void sendIn(Person& p);
    void refreshDoorInflow();
    void freeSlot(Person& p);
    void setState(uint32_t i, NpcState st);
    void orient(uint32_t i);
    void slowTurn(uint32_t i);
    void nearTurn();
    uint32_t clip(NpcState st) const;
    uint32_t roll();
    float roll01() { return static_cast<float>(roll() & 0xFFFFFFu) / 16777216.0f; }
    static uint32_t personRoll(Person& p);

    WorldShape m_shape;
    StreetNet m_net;
    OsmCityInfo m_city = {};
    uint64_t m_cityId = 0;
    std::string m_speciesRaw;
    std::vector<WeightedSpecies> m_speciesPool;
    LocalClock m_clock;
    Viewer m_view;
    Setup m_setup;
    float m_velocity[3] = { 0.0f, 0.0f, 0.0f };
    double m_now = 0.0;
    float m_dt = 0.0f;
    bool m_started = false;
    bool m_shown = false;
    bool m_danger = false;
    double m_arrivedS = 0.0;
    double m_directS = -1.0e30;
    double m_doorCredit = 0.0;
    double m_moveCredit = 0.0;
    uint32_t m_want = 0;
    uint32_t m_goingIn = 0;
    uint32_t m_inner = 0;
    float m_spread = 300.0f;
    uint32_t m_frame = 0;
    uint32_t m_serial = 0;
    uint32_t m_seed = 0x1234567u;
    uint32_t m_attached = 0;
    uint32_t m_steps = 0;
    uint32_t m_forced = 0;
    uint32_t m_workUnits = 0;
    uint32_t m_dialogue = 0;
    OsmBuilding m_open = 0;
    uint32_t m_arrivals = 0;
    uint32_t m_slotGeneration = 0;
    std::vector<Person> m_people;
    std::vector<OsmActorInstance> m_inst;
    std::vector<OsmActorInstance> m_none;
    std::vector<uint32_t> m_near;
    std::vector<uint32_t> m_gone;
    std::vector<uint8_t> m_slots;    // who stands in a place's group, one bit each
    std::vector<double> m_doorFree;
    std::vector<uint16_t> m_doorInflow;
    double m_inflowS = -1.0e30;
    std::vector<int32_t> m_hashHead, m_hashNext;
    std::vector<BanterEvent> m_banter;
    Picks m_picks;
};

} // namespace npc