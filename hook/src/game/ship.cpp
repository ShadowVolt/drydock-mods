// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): which functions and
// places tell a ship's state.
#include "ship.h"

#include "calls.h"
#include "modlimits.h"
#include "privacy.h"
#include "scene_place.h"

#include <QMutexLocker>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ship {

namespace {

// AuSysId (global/world/dbcommodity.h:1206-1260): a system, and which one where there can be several. The game's sets of them go by this same hash (:1307).
struct SysId
{
    int system = 0;
    quint16 which = 0;
    bool operator==(const SysId& o) const { return system == o.system && which == o.which; }
    bool isStructural() const { return system == 4 || system == 3 || system == 1; } // SYS_Hull, SYS_Hold, SYS_Fuel
};
uint qHash(const SysId& s)
{
    return uint(s.system) << 16 | s.which;
}

// 0 to 1; 0 of nothing.
float share(double left, double most)
{
    return most > 0 ? float(std::min(std::max(left / most, 0.), 1.)) : 0.f;
}

constexpr double kIdsAgain = 2; // seconds until a ship's list of systems is asked for again
constexpr double kStands = 1.8; // feet a second: under this the game says that something isn't moving (a foot a second along each axis, daatom.h:2902-2914)

constexpr uint32_t kMaxRooms = 128;
constexpr uint32_t kMaxNeeds = 128;
constexpr uint32_t kMaxShots = 256;
constexpr uint32_t kMaxWeapons = 128;

const char* systemDisplayName(uint32_t kind)
{
    switch (kind) {
    case OSM_SYSTEM_CONSOLE: return "Console";
    case OSM_SYSTEM_FUEL: return "Fuel";
    case OSM_SYSTEM_DRIVE: return "Maneuver Drive";
    case OSM_SYSTEM_HOLD: return "Hold";
    case OSM_SYSTEM_HULL: return "Hull";
    case OSM_SYSTEM_VEHICLE_LAUNCH: return "Vehicle Launch";
    case OSM_SYSTEM_LIFE_SUPPORT: return "Life Support";
    case OSM_SYSTEM_POWER_PLANT: return "Power Plant";
    case OSM_SYSTEM_SENSORS: return "Sensors";
    case OSM_SYSTEM_SHIELDS: return "Shields";
    case OSM_SYSTEM_SURGERY: return "Surgery";
    case OSM_SYSTEM_TRANSPORTER: return "Transporter";
    case OSM_SYSTEM_TURRET: return "Turret";
    case OSM_SYSTEM_WEAPON: return "Weapon";
    case OSM_SYSTEM_FTL: return "FTL Drive";
    case OSM_SYSTEM_CAPACITOR: return "Capacitor";
    case OSM_SYSTEM_VEHICLE_LANDING: return "Vehicle Landing";
    default: return "";
    }
}

bool isPlayerSeated(const ShipCopy& copy)
{
    return copy.aboard && std::any_of(copy.stations.cbegin(), copy.stations.cend(), [](const OsmStation& st) {
        return st.who == OSM_THIS_PLAYER;
    });
}

bool isAttackerVisibleNonHiding(const ShipCopy& copy, const ShotEntry& entry)
{
    if (entry.shot.by == OSM_SHOT_BAY || entry.shot.by == OSM_SHOT_TURRET)
        return true;
    if (copy.source == 0 || entry.attackerId == 0)
        return false;
    for (const OsmContact& c : copy.contacts) {
        if (c.id == entry.attackerId)
            return (c.flags & OSM_HIDES) == 0;
    }
    return false;
}

template <class T> uint32_t copyOut(const QVector<T>& items, uint32_t cap, T* out, uint32_t stride, uint32_t most)
{
    const uint32_t total = std::min(uint32_t(items.size()), cap);
    if (out && stride > 0) {
        const uint32_t n = std::min(total, most);
        const size_t bytes = std::min<size_t>(stride, sizeof(T));
        for (uint32_t i = 0; i < n; ++i)
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &items[int(i)], bytes);
    }
    return total;
}

} // namespace

bool readCrewCapacity(const void* ship, unsigned (*const crewBerths[4])(const void*), uint32_t* outCapacity)
{
    uint32_t total = 0;
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        if (crewBerths && crewBerths[i]) {
            total += crewBerths[i](ship);
            any = true;
        }
    }
    if (outCapacity)
        *outCapacity = total;
    return any;
}

bool readShipToParent(const void* ship, bool inSpacecraft, const game::AtomTypes& types,
                      const void* (*parentFn)(const void*), int atomIdOffset, int posLockOffset, int posMatrixOffset,
                      float outToParent[12], uint32_t* outParentAtom)
{
    if (outParentAtom)
        *outParentAtom = 0;
    const void* const parentAtom = parentFn ? parentFn(ship) : nullptr;
    if (!inSpacecraft && !types.isWorld(parentAtom))
        return false;
    if (inSpacecraft && parentAtom && atomIdOffset && outParentAtom)
        *outParentAtom = readAt<uint32_t>(parentAtom, atomIdOffset);
    if (posLockOffset && posMatrixOffset) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(reinterpret_cast<const char*>(ship) + posLockOffset));
        double c16[16] = {};
        {
            QReadLocker locker(lock);
            std::memcpy(c16, reinterpret_cast<const char*>(ship) + posMatrixOffset, sizeof(c16));
        }
        if (std::all_of(c16, c16 + 16, [](double v) { return std::isfinite(v); })) {
            // Column by column to three rows of four.
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 4; ++col)
                    outToParent[row * 4 + col] = float(c16[col * 4 + row]);
        }
    }
    return true;
}

void maskShotFromIfHidden(OsmShot* shot, bool attackerVisibleNonHiding)
{
    if (!shot || attackerVisibleNonHiding)
        return;
    shot->from[0] = shot->to[0];
    shot->from[1] = shot->to[1];
    shot->from[2] = shot->to[2];
}

bool isShipLanded(bool onGround, double speedFps, bool inAtmosphere, bool inSpacecraft)
{
    return onGround && speedFps < kStands && inAtmosphere && !inSpacecraft;
}

uint32_t resolveShipFlags(const ShipFlagInputs& in)
{
    uint32_t flags = 0;
    if (in.shipStructure == 4u) // SC_Station
        flags |= OSM_SHIP_IS_STATION;
    if (in.isPrivate)
        flags |= OSM_SHIP_IS_PRIVATE;
    if (in.isPirate)
        flags |= OSM_SHIP_IS_PIRATE;
    if (in.hasBar)
        flags |= OSM_SHIP_HAS_BAR;
    if (in.hasPantry)
        flags |= OSM_SHIP_HAS_PANTRY;
    if (in.hasGravLs)
        flags |= OSM_SHIP_HAS_GRAV_LS;
    if (in.onGround && in.inSpacecraft)
        flags |= OSM_SHIP_DOCKED_IN_BAY;
    if (in.directlyAboard)
        flags |= OSM_SHIP_DIRECTLY_ABOARD;
    return flags;
}

// All take the ship alone, but where it says so.
struct Ships::Calls
{
    using Bool = bool (*)(const void*);
    QString (*name)(const void*) = nullptr;
    QString (*designName)(const void*) = nullptr;
    int (*alert)(const void*) = nullptr; // ALERT_CONDITION: green, yellow, red (util/audef.h:69-74)
    quint8 (*fuelPercent)(const void*) = nullptr;
    quint32 (*fuelCapacity)(const void*) = nullptr;
    float (*capacitorLevel)(const void*) = nullptr;
    float (*capacitorMax)(const void*) = nullptr;
    unsigned (*structureHits)(const void*) = nullptr;
    unsigned (*structureDamage)(const void*) = nullptr;
    void (*systemIds)(const void*, QSet<SysId>* ids, bool structural) = nullptr;
    quint32 (*systemHits)(const void*, const SysId*) = nullptr;
    quint32 (*systemHitsLeft)(const void*, const SysId*) = nullptr;
    double (*shieldUnits)(const void*) = nullptr;
    float (*sensorRange)(const void*) = nullptr;
    double (*speed)(const void*) = nullptr;
    struct Switch
    {
        uint32_t bit;
        const char* works;
        const char* has;
    };
    Bool works[5] = {}, has[6] = {};
    // API 1.1 optional getters.
    Bool onGround = nullptr;
    bool knowsOn = false; // all that `on` and `fitted` need
    bool (*inAtmosphere)(const void*) = nullptr;
    bool (*hasFtlDrive)(const void*) = nullptr;
    bool (*isAnyFtlHot)(const void*) = nullptr;
    bool (*isAnyFtlWorking)(const void*) = nullptr;
    int (*weaponBays)(const void*) = nullptr;
    void (*weaponBayIds)(const void*, QList<unsigned short>&) = nullptr;
    bool (*weaponBayCanFire)(const void*, unsigned short) = nullptr;
    int (*turrets)(const void*) = nullptr;
    float (*ftlUnitsToEngage)(const void*) = nullptr;
    double (*gravity)(const void*, double) = nullptr;
    // API 1.2 optional getters (null-checked; safe when absent in older/unmatched builds).
    double (*shieldUnitsMax)(const void*) = nullptr;
    bool (*isBurning)(const void*) = nullptr;
    qint8 (*throttle)(const void*) = nullptr;
    int (*warpSetting)(const void*) = nullptr;
    bool (*hasLifeSupport)(const void*) = nullptr;
    bool (*lifeSupportWorking)(const void*) = nullptr;
    const void* (*findEnvironment)(const void*) = nullptr;
    QString (*systemName)(const void*, const SysId&) = nullptr;
    void (*partsDamage)(const void*, void*) = nullptr;
    QString (*commodityName)(const void*, int) = nullptr;
    void** gpAuGlobal = nullptr;
    bool (*isTurretPose)(const void*) = nullptr;
    float (*airPressure)(const void*, const QString&) = nullptr;
    // API 1.3 optional verified getters.
    bool (*inSpacecraft)(const void*) = nullptr;
    const void* (*parent)(const void*) = nullptr;
    int (*structure)(const void*) = nullptr;
    unsigned int (*cargoCapVol)(const void*) = nullptr;
    unsigned int (*cargoUsedVol)(const void*) = nullptr;
    float (*stationTradeRange)(const void*) = nullptr;
    uint32_t (*empireId)(const void*) = nullptr;
    unsigned (*crewBerths[4])(const void*) = {}; // captain, officers, crew, troops
    game::AtomTypes types;
    const void* (*lockDesign)(const void*) = nullptr;
    void (*unlockDesign)(const void*) = nullptr;
    const void* (*designParts)(const void*) = nullptr;
    bool (*hasBar)(const void*) = nullptr;
    bool (*hasPantry)(const void*) = nullptr;
    int atomNameEntry = -1;

    // By what is on, and what is there at all.
    static constexpr Switch kSwitches[] = {
        {OSM_POWER_PLANT, names::kPowerPlantWorking, names::kHasPowerPlant}, {OSM_SHIELDS, names::kShieldsWorkingAndOn, names::kHasShields},
        {OSM_SENSORS, names::kSensorsWorking, names::kHasSensors},           {OSM_DRIVE, names::kGravityDriveWorking, names::kHasManeuverDrive},
        {OSM_FTL, names::kIsAnyFtlDriveHot, names::kHasFtlDrive},
    };

    explicit Calls(const Binding& game)
    {
        take(game, name, names::kName);
        take(game, designName, names::kDesignName);
        take(game, alert, names::kAlertCondition);
        take(game, fuelPercent, names::kFuelPercent);
        take(game, fuelCapacity, names::kFuelCapacity);
        take(game, capacitorLevel, names::kCapacitorLevel);
        take(game, capacitorMax, names::kCapacitorMax);
        take(game, structureHits, names::kDesignHitsStructural);
        take(game, structureDamage, names::kHitsDamageStructural);
        take(game, systemIds, names::kSystemIds);
        take(game, systemHits, names::kSystemHits);
        take(game, systemHitsLeft, names::kSystemHitsLeft);
        take(game, shieldUnits, names::kShieldUnitsWorking);
        take(game, sensorRange, names::kSensorRange);
        take(game, speed, names::kSpeed);
        take(game, onGround, names::kIsOnGround);
        take(game, inAtmosphere, "_ZNK6DaAtom14IsInAtmosphereEv");
        take(game, hasFtlDrive, "_ZNK4DaSc11HasFTLDriveEv");
        take(game, isAnyFtlHot, "_ZNK4DaSc16IsAnyFTLDriveHotEv");
        take(game, isAnyFtlWorking, "_ZNK4DaSc20IsAnyFTLDriveWorkingEv");
        take(game, weaponBays, "_ZNK4DaSc10WeaponBaysEv");
        take(game, weaponBayIds, "_ZNK4DaSc12WeaponBayIdsER5QListItE");
        take(game, weaponBayCanFire, "_ZNK4DaSc16WeaponBayCanFireEt");
        take(game, turrets, "_ZNK4DaSc7TurretsEv");
        take(game, ftlUnitsToEngage, "_ZNK4DaSc21FTLDriveUnitsToEngageEv");
        take(game, gravity, "_ZNK4DaSc7GravityEd");
        take(game, shieldUnitsMax, "_ZNK4DaSc11ShieldUnitsEv");
        take(game, isBurning, "_ZNK6DaUnit9IsBurningEv");
        take(game, throttle, "_ZNK8DaVessel8ThrottleEv");
        take(game, warpSetting, "_ZNK4DaSc11WarpSettingEv");
        take(game, hasLifeSupport, "_ZNK4DaSc14HasLifeSupportEv");
        take(game, lifeSupportWorking, "_ZNK8DaVessel18LifeSupportWorkingEv");
        take(game, findEnvironment, names::kFindEnvironmentAtom);
        take(game, systemName, "_ZNK10AuScReport10SystemNameERK7AuSysId");
        take(game, partsDamage, "_ZNK8AuDamage11PartsDamageER13AuRepairParts");
        take(game, commodityName, "_ZNK8AuGlobal13CommodityNameE11COMMODITYID");
        take(game, gpAuGlobal, "gp_AuGlobal");
        take(game, isTurretPose, "_ZNK10DaCreature12IsTurretPoseEv");
        take(game, airPressure, "_ZNK4DaSc11AirPressureERK7QString");
        take(game, inSpacecraft, names::kAtomIsInSpacecraft);
        take(game, parent, names::kAtomParent);
        take(game, structure, names::kScStructure);
        take(game, cargoCapVol, names::kScCargoCapacityVolume);
        take(game, cargoUsedVol, names::kVesselCargoTotalVolume);
        take(game, stationTradeRange, names::kVesselStationTradeRange);
        take(game, empireId, names::kEmpireId);
        take(game, crewBerths[0], "_ZNK4DaSc14CaptainsBerthsEv");
        take(game, crewBerths[1], "_ZNK4DaSc13OfficerBerthsEv");
        take(game, crewBerths[2], "_ZNK4DaSc10CrewBerthsEv");
        take(game, crewBerths[3], "_ZNK4DaSc11TroopBerthsEv");
        types.bind(game);
        take(game, lockDesign, game::kLockDesign);
        take(game, unlockDesign, game::kUnlockDesign);
        take(game, designParts, game::kDesignParts);
        take(game, hasBar, names::kScPartsHasBar);
        take(game, hasPantry, names::kScPartsHasPantry);
        atomNameEntry = game.slotOf(names::kAtomTable, names::kAtomName);
        knowsOn = onGround && game.at().vesselCloaked && game.at().vesselMoored;
        for (int i = 0; i < 5; ++i) {
            take(game, works[i], kSwitches[i].works);
            take(game, has[i], kSwitches[i].has);
            knowsOn = knowsOn && works[i] && has[i];
        }
        take(game, has[5], names::kHasCloakingShield);
        knowsOn = knowsOn && has[5];
    }
};

struct Ships::Work
{
    explicit Work(const Binding& game) : contacts(game) {}

    // Its systems, in one order for as long as it has this design. Asking for them again and again would take most of the time that a copy takes.
    uint32_t design = 0;
    int parts = -1;
    double idsAgain = 0;
    QVector<SysId> ids;
    QVector<quint32> hits;
    QVector<OsmSystem> systems; // each whole

    // Deduplication key set for AuEffect impact records (tmStart, visual, pos).
    bool impactsSeeded = false;
    QSet<QByteArray> seenImpacts;

    Contacts contacts;
};

QStringList missing(const Binding& game)
{
    QStringList out = game.unknown();
    for (const char* const name : names::kAll)
        if (!game.fn(name))
            out << QLatin1String(name);
    for (const names::Entry& e : names::kEntries)
        if (game.fn(e.table) && game.fn(e.function) && game.slotOf(e.table, e.function) < 0)
            out << QStringLiteral("%1 in %2").arg(QLatin1String(e.function), QLatin1String(e.table));
    return out;
}

Ships::Ships(const Binding& game) : m_game(game), m_calls(new Calls(game)), m_crew(game) {}
Ships::~Ships() = default;

OsmShip Ships::handleLocked(uint32_t atom)
{
    OsmShip& known = m_byAtom[atom];
    if (!known) {
        known = ++m_last;
        Known k;
        k.atom = atom;
        k.drawnAt = m_now;
        m_ships.insert(known, k);
    }
    return known;
}

OsmShip Ships::handle(const DaSc* ship)
{
    if (!ship || !m_game.build())
        return 0;
    const uint32_t atom = readAt<uint32_t>(ship, m_game.at().atomId);
    const QMutexLocker lock(&m_lock);
    return atom ? handleLocked(atom) : 0;
}

OsmShip Ships::findHandle(const DaSc* ship) const
{
    if (!ship || !m_game.build())
        return 0;
    const uint32_t atom = readAt<uint32_t>(ship, m_game.at().atomId);
    if (!atom)
        return 0;
    const QMutexLocker lock(&m_lock);
    return m_byAtom.value(atom, 0);
}

QVector<OsmShip> Ships::beginFrame(double now)
{
    const QMutexLocker lock(&m_lock);
    m_now = now;
    QVector<OsmShip> gone;
    for (auto it = m_ships.begin(); it != m_ships.end();) {
        if (now - it->drawnAt < limits::kForgetAfter) {
            ++it;
            continue;
        }
        gone.append(it.key());
        m_byAtom.remove(it->atom);
        it = m_ships.erase(it);
    }
    return gone;
}

OsmShip Ships::drawn(const DaSc* ship, const Design& design, double now, bool contacts)
{
    const OsmShip h = handle(ship);
    if (!h)
        return 0;
    std::shared_ptr<Work> work;
    {
        const QMutexLocker lock(&m_lock);
        Known& known = m_ships[h];
        known.drawnAt = now;
        if (known.copied && now - known.copy.at < limits::kCopyEvery)
            return h;
        if (!known.work)
            known.work = std::make_shared<Work>(m_game);
        work = known.work;
    }
    uint32_t parentAtom = 0;
    ShipCopy copy = copyOf(ship, design, now, contacts, work.get(), &parentAtom);

    const QMutexLocker lock(&m_lock);
    if (parentAtom)
        copy.state.parent_ship = m_byAtom.value(parentAtom, 0);
    Known& known = m_ships[h];
    if (known.copied)
        for (const OsmEvent& e : eventsBetween(known.copy, copy))
            m_events.append({h, e});
    known.copy = copy;
    known.copied = true;
    return h;
}

QVector<ShipEvent> Ships::takeEvents()
{
    const QMutexLocker lock(&m_lock);
    QVector<ShipEvent> events;
    events.swap(m_events);
    return events;
}

void Ships::setHideUnnamedSystems(bool hide)
{
    m_hideUnnamedSystems.store(hide, std::memory_order_relaxed);
}

bool Ships::hideUnnamedSystems() const
{
    return m_hideUnnamedSystems.load(std::memory_order_relaxed);
}

bool Ships::state(OsmShip ship, OsmShipState* out) const
{
    const bool hideUnnamed = m_hideUnnamedSystems.load(std::memory_order_relaxed);
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    const bool known = it != m_ships.constEnd() && it->copied;
    *out = known ? it->copy.state : OsmShipState{};
    out->size = sizeof *out;
    if (known && hideUnnamed) {
        if (out->place[0] != '\0')
            putText(out->place, scrubUnnamedSystem(QString::fromUtf8(out->place)));
        if (out->ftl_dest[0] != '\0')
            putText(out->ftl_dest, scrubUnnamedSystem(QString::fromUtf8(out->ftl_dest)));
    }
    return known;
}

QVector<OsmSystem> Ships::systems(OsmShip ship) const
{
    const QMutexLocker lock(&m_lock);
    return m_ships.value(ship).copy.systems;
}

QVector<OsmStation> Ships::stations(OsmShip ship) const
{
    const QMutexLocker lock(&m_lock);
    return m_ships.value(ship).copy.stations;
}

QVector<OsmContact> Ships::contacts(OsmShip ship, uint32_t* source) const
{
    const bool hideUnnamed = m_hideUnnamedSystems.load(std::memory_order_relaxed);
    const QMutexLocker lock(&m_lock);
    const Known known = m_ships.value(ship);
    *source = known.copy.source;
    QVector<OsmContact> out = known.copy.contacts;
    filterHiddenContacts(&out, known.copy.source);
    if (hideUnnamed)
        for (OsmContact& c : out)
            scrubContactName(&c, true);
    return out;
}

bool Ships::aboard(OsmShip ship) const
{
    const QMutexLocker lock(&m_lock);
    return m_ships.value(ship).copy.aboard;
}

bool Ships::shipAboard(OsmShip ship) const
{
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    return it != m_ships.constEnd() && it->copied && it->copy.aboard;
}

uint32_t Ships::rooms(OsmShip ship, OsmRoom* out, uint32_t stride, uint32_t most) const
{
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    if (it == m_ships.constEnd() || !it->copied || !it->copy.aboard)
        return 0;
    return copyOut(it->copy.rooms, kMaxRooms, out, stride, most);
}

uint32_t Ships::repairNeeds(OsmShip ship, OsmNeed* out, uint32_t stride, uint32_t most) const
{
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    if (it == m_ships.constEnd() || !it->copied || !it->copy.aboard)
        return 0;
    return copyOut(it->copy.repairNeeds, kMaxNeeds, out, stride, most);
}

uint32_t Ships::shots(OsmShip ship, OsmShot* out, uint32_t stride, uint32_t most) const
{
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    if (it == m_ships.constEnd() || !it->copied || !it->copy.aboard)
        return 0;
    const ShipCopy& copy = it->copy;
    const uint32_t total = std::min(uint32_t(copy.shots.size()), kMaxShots);
    if (out && stride > 0) {
        const uint32_t n = std::min(total, most);
        const size_t bytes = std::min<size_t>(stride, sizeof(OsmShot));
        for (uint32_t i = 0; i < n; ++i) {
            const ShotEntry& entry = copy.shots[int(i)];
            OsmShot safe = entry.shot;
            // CRITICAL ANTI-CHEAT: mask from[] = to[] for any attacker not present as a non-hiding contact.
            maskShotFromIfHidden(&safe, isAttackerVisibleNonHiding(copy, entry));
            std::memcpy(reinterpret_cast<char*>(out) + size_t(i) * stride, &safe, bytes);
        }
    }
    return total;
}

uint32_t Ships::weapons(OsmShip ship, OsmWeapon* out, uint32_t stride, uint32_t most) const
{
    const QMutexLocker lock(&m_lock);
    const auto it = m_ships.constFind(ship);
    if (it == m_ships.constEnd() || !it->copied || !isPlayerSeated(it->copy))
        return 0;
    return copyOut(it->copy.weapons, kMaxWeapons, out, stride, most);
}

bool Ships::where(OsmWhere* out) const
{
    if (!out)
        return false;
    const QMutexLocker lock(&m_lock);
    *out = OsmWhere{};
    out->size = sizeof(OsmWhere);
    if (m_hasExplicitWhere) {
        *out = m_where;
        out->size = sizeof(OsmWhere);
        return true;
    }
    // Prefer the innermost OSM_SHIP_DIRECTLY_ABOARD ship over an ancestor station that also sets m_IsAboard.
    QSet<OsmShip> parentShips;
    for (auto it = m_ships.constBegin(); it != m_ships.constEnd(); ++it) {
        if (it->copied && it->copy.aboard && it->copy.state.parent_ship != 0)
            parentShips.insert(it->copy.state.parent_ship);
    }
    OsmShip chosen = 0;
    int bestRank = -1;
    for (auto it = m_ships.constBegin(); it != m_ships.constEnd(); ++it) {
        if (!it->copied || !it->copy.aboard)
            continue;
        const OsmShipState& s = it->copy.state;
        const bool direct = (s.has & OSM_HAS_CREW_META) && (s.ship_flags & OSM_SHIP_DIRECTLY_ABOARD);
        const bool leaf = !parentShips.contains(it.key());
        const int rank = (direct ? 4 : 0) + (leaf ? 2 : 0) + (s.parent_ship != 0 ? 1 : 0);
        if (rank > bestRank || (rank == bestRank && (chosen == 0 || it.key() < chosen))) {
            bestRank = rank;
            chosen = it.key();
        }
    }
    if (!chosen)
        return false;
    const OsmShipState& s = m_ships.constFind(chosen)->copy.state;
    out->aboard = chosen;
    out->at = ((s.has & OSM_HAS_ON) && (s.on & OSM_LANDED)) ? OSM_AT_PLANET : OSM_AT_SPACE;
    out->breathable = ((s.has & OSM_HAS_ON) && (s.on & OSM_LIFE_SUPPORT)) ? 1u : 0u;
    out->night = 0u;
    return true;
}

void Ships::setSnapshotForTest(OsmShip ship, const ShipCopy& copy)
{
    if (!ship)
        return;
    const QMutexLocker lock(&m_lock);
    Known& k = m_ships[ship];
    k.copied = true;
    k.drawnAt = copy.at;
    k.copy = copy;
    k.copy.state.size = sizeof(OsmShipState);
    if (ship > m_last)
        m_last = ship;
}

void Ships::setWhereForTest(const OsmWhere& where)
{
    const QMutexLocker lock(&m_lock);
    m_where = where;
    m_where.size = sizeof(OsmWhere);
    m_hasExplicitWhere = true;
}

ShipCopy Ships::copyOf(const DaSc* ship, const Design& design, double now, bool contacts, Work* work, uint32_t* parentAtomOut) const
{
    if (parentAtomOut)
        *parentAtomOut = 0;
    const Calls& c = *m_calls;
    const Offsets& at = m_game.at();
    const bool hideUnnamed = m_hideUnnamedSystems.load(std::memory_order_relaxed);
    ShipCopy copy;
    copy.at = now;
    copy.aboard = readAt<quint8>(ship, at.scIsAboard) != 0;
    OsmShipState& s = copy.state;
    s.size = sizeof s;

    const bool inAtmo = c.inAtmosphere ? c.inAtmosphere(ship) : false;
    const bool inSc = c.inSpacecraft ? c.inSpacecraft(ship) : false;
    bool onGroundNow = false;

    if (c.alert) {
        s.alert = uint32_t(c.alert(ship));
        s.has |= OSM_HAS_ALERT;
    }
    double speed = 0;
    if (c.speed) {
        speed = c.speed(ship);
        s.speed_fps = float(speed);
        s.has |= OSM_HAS_SPEED;
    }
    if (c.knowsOn) {
        for (int i = 0; i < 5; ++i) {
            s.on |= c.works[i](ship) ? Calls::kSwitches[i].bit : 0;
            s.fitted |= c.has[i](ship) ? Calls::kSwitches[i].bit : 0;
        }
        s.fitted |= c.has[5](ship) ? OSM_CLOAK : 0;
        s.on &= s.fitted; // until the design has come, the game gives some the benefit of the doubt
        s.on |= readAt<quint8>(ship, at.vesselCloaked) ? OSM_CLOAK : 0;
        s.on |= readAt<quint8>(ship, at.vesselMoored) ? OSM_MOORED : 0;
        onGroundNow = c.onGround(ship);
        // Gate OSM_LANDED by IsInAtmosphere() && !IsInSpacecraft() so bay-docked ships in deep space stay OSM_AT_SPACE.
        s.on |= isShipLanded(onGroundNow, speed, inAtmo, inSc) ? OSM_LANDED : 0;
        if (c.hasLifeSupport && c.hasLifeSupport(ship)) {
            s.fitted |= OSM_LIFE_SUPPORT;
            if (c.lifeSupportWorking && c.lifeSupportWorking(ship))
                s.on |= OSM_LIFE_SUPPORT;
        }
        s.has |= OSM_HAS_ON;
    }
    if (c.structureHits && c.structureDamage) {
        const double most = c.structureHits(ship);
        if (most > 0) {
            s.structure = share(most - c.structureDamage(ship), most);
            s.has |= OSM_HAS_STRUCTURE;
        }
    }
    if (c.fuelCapacity && c.fuelPercent && c.fuelCapacity(ship)) {
        s.fuel = share(c.fuelPercent(ship), 100);
        s.has |= OSM_HAS_FUEL;
    }
    if (c.capacitorLevel && c.capacitorMax) {
        const float level = c.capacitorLevel(ship);
        const float most = c.capacitorMax(ship);
        if (double(most) > 0) {
            s.capacitor = share(double(level), double(most));
            s.has |= OSM_HAS_CAPACITOR;
        }
        s.capacitor_units = level;
        s.capacitor_most = most;
        s.has |= OSM_HAS_UNITS;
    }
    const Calls::Bool hasShields = c.has[1], hasSensors = c.has[2];
    if (hasShields && c.shieldUnits && at.vesselShields && hasShields(ship)) {
        const double most = c.shieldUnits(ship);
        for (int i = 0; i < 6; ++i)
            s.shields[i] = share(readAt<double>(ship, at.vesselShields + 8 * i), most);
        s.shield_units_working = float(most);
        if (c.shieldUnitsMax)
            s.shield_units = float(c.shieldUnitsMax(ship));
        s.has |= OSM_HAS_SHIELDS | OSM_HAS_UNITS;
    }
    if (c.throttle) {
        s.throttle = int32_t(c.throttle(ship));
        s.has |= OSM_HAS_THROTTLE;
    }
    if (c.warpSetting)
        s.warp_setting = int32_t(c.warpSetting(ship));
    if (c.isBurning) {
        s.burning = c.isBurning(ship) ? 1u : 0u;
        s.has |= OSM_HAS_FIRE;
    }
    if (c.findEnvironment && c.atomNameEntry >= 0) {
        const void* const env = c.findEnvironment(ship);
        if (env) {
            QString placeName = entryOf<QString (*)(const void*)>(env, c.atomNameEntry)(env);
            if (hideUnnamed)
                placeName = scrubUnnamedSystem(placeName);
            if (!placeName.isEmpty()) {
                putText(s.place, placeName);
                s.has |= OSM_HAS_PLACE;
            }
        }
    }
    if (hasSensors && c.sensorRange && hasSensors(ship)) {
        s.sensor_range_ft = c.sensorRange(ship);
        s.has |= OSM_HAS_SENSOR_RANGE;
    }
    if (c.name) {
        const QString name = c.name(ship);
        putText(s.name, name);
        s.has |= name.isEmpty() ? 0 : OSM_HAS_NAME;
    }
    if (c.designName) {
        const QString name = c.designName(ship);
        putText(s.design, name);
        s.has |= name.isEmpty() ? 0 : OSM_HAS_DESIGN;
    }

    if (c.systemIds && c.systemHits && c.systemHitsLeft) {
        if (now >= work->idsAgain || work->design != design.id || work->parts != design.parts) {
            work->idsAgain = now + kIdsAgain;
            work->design = design.id;
            work->parts = design.parts;
            QSet<SysId> all;
            c.systemIds(ship, &all, true);
            c.systemIds(ship, &all, false);
            work->ids.clear();
            for (const SysId& id : qAsConst(all))
                work->ids.append(id);
            std::sort(work->ids.begin(), work->ids.end(), [](const SysId& a, const SysId& b) { return qHash(a) < qHash(b); });
            work->hits.clear();
            work->systems.clear();
            for (int i = 0; i < work->ids.size();) {
                const SysId id = work->ids[i];
                const quint32 hits = c.systemHits(ship, &id);
                if (!hits) { // nothing of it can be lost
                    work->ids.remove(i);
                    continue;
                }
                OsmSystem o = {};
                o.kind = systemKind(id.system);
                o.part = id.which;
                // placeOf prefers BIT_HIDE Mesh #osm1-x-sys-<key> overrides (all 9 canonical keys, lowest part ID wins) over auto-inferred coords.
                if (const SystemPart* const place = placeOf(design.systems, o.kind, o.part)) {
                    o.placed = 1;
                    std::copy(place->middle, place->middle + 3, o.at);
                }
                putText(o.name, QLatin1String(systemDisplayName(o.kind)));
                work->hits.append(hits);
                work->systems.append(o);
                ++i;
            }
        }
        copy.systems = work->systems;
        for (int i = 0; i < copy.systems.size(); ++i) {
            OsmSystem& o = copy.systems[i];
            o.left = share(c.systemHitsLeft(ship, &work->ids[i]), work->hits[i]);
            if (s.has & OSM_HAS_ON) {
                switch (o.kind) {
                case OSM_SYSTEM_POWER_PLANT: o.on = (s.on & OSM_POWER_PLANT) ? 1u : 0u; break;
                case OSM_SYSTEM_SHIELDS: o.on = (s.on & OSM_SHIELDS) ? 1u : 0u; break;
                case OSM_SYSTEM_SENSORS: o.on = (s.on & OSM_SENSORS) ? 1u : 0u; break;
                case OSM_SYSTEM_DRIVE: o.on = (s.on & OSM_DRIVE) ? 1u : 0u; break;
                case OSM_SYSTEM_FTL: o.on = (s.on & OSM_FTL) ? 1u : 0u; break;
                case OSM_SYSTEM_LIFE_SUPPORT:
                    o.on = (s.fitted & OSM_LIFE_SUPPORT) ? ((s.on & OSM_LIFE_SUPPORT) ? 1u : 0u) : (o.left > 0.f ? 1u : 0u);
                    break;
                default: o.on = o.left > 0.f ? 1u : 0u; break;
                }
            } else {
                o.on = o.left > 0.f ? 1u : 0u;
            }
            if (work->ids[i].isStructural())
                continue;
            s.worst_system = s.has & OSM_HAS_WORST_SYSTEM ? std::min(s.worst_system, o.left) : o.left;
            s.has |= OSM_HAS_WORST_SYSTEM;
        }
    }

    copy.stations = design.stations;
    m_crew.whoIsAt(ship, &copy.stations);
    if (contacts)
        copy.contacts = work->contacts.of(ship, m_crew, copy.stations, now, &copy.source, hideUnnamed);

    // API 1.1: Attitude (forward/up) and velocity from DaAtom::m_Pos / m_Vector under m_PosLock.
    if (at.atomPosLock && at.atomPosMatrix && at.atomVector) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(reinterpret_cast<const char*>(ship) + at.atomPosLock));
        double c16[16] = {};
        double vel[3] = {};
        {
            QReadLocker locker(lock);
            std::memcpy(c16, reinterpret_cast<const char*>(ship) + at.atomPosMatrix, sizeof(c16));
            std::memcpy(vel, reinterpret_cast<const char*>(ship) + at.atomVector, sizeof(vel));
        }
        const double fx = c16[4], fy = c16[5], fz = c16[6];
        const double ux = c16[8], uy = c16[9], uz = c16[10];
        const double fl = std::sqrt(fx * fx + fy * fy + fz * fz);
        const double ul = std::sqrt(ux * ux + uy * uy + uz * uz);
        if (std::isfinite(fl) && std::isfinite(ul) && fl > 1e-6 && ul > 1e-6) {
            s.forward[0] = float(fx / fl);
            s.forward[1] = float(fy / fl);
            s.forward[2] = float(fz / fl);
            s.up[0] = float(ux / ul);
            s.up[1] = float(uy / ul);
            s.up[2] = float(uz / ul);
            s.has |= OSM_HAS_ATTITUDE;
        }
        if (std::isfinite(vel[0]) && std::isfinite(vel[1]) && std::isfinite(vel[2])) {
            s.velocity_fps[0] = float(vel[0]);
            s.velocity_fps[1] = float(vel[1]);
            s.velocity_fps[2] = float(vel[2]);
            s.has |= OSM_HAS_VELOCITY;
        }
    }

    // API 1.1/1.2: Live combat impacts and active weapon shots from DaAtom::m_Effects (AuEffectArray*).
    if (at.atomEffectsLock && at.atomEffects && readAt<const void*>(ship, at.atomEffects)) {
        auto* lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(reinterpret_cast<const char*>(ship) + at.atomEffectsLock));
        struct RawImpact
        {
            qint64 tmStart;
            int visual;
            float gain;
            float secOff;
            bool shield;
            double pos[3];
        };
        struct RawShot
        {
            int visual;
            float secOff;
            double from[3];
            double to[3];
        };
        QVector<RawImpact> raw;
        QVector<RawShot> rawShots;
        {
            QReadLocker locker(lock);
            const void* effArr = readAt<const void*>(ship, at.atomEffects);
            if (effArr) {
                const char* listData = readAt<const char*>(effArr, 0);
                if (listData) {
                    const int begin = readAt<int>(listData, 8);
                    const int end = readAt<int>(listData, 12);
                    const int count = end - begin;
                    if (begin >= 0 && count > 0 && count < 4096) {
                        for (int i = begin; i < end; ++i) {
                            const char* eff = readAt<const char*>(listData, 16 + i * 8);
                            if (!eff)
                                continue;
                            const int vis = readAt<int>(eff, 0xa8);
                            const float secOff = readAt<float>(eff, 0x60);
                            const float age = (std::isfinite(secOff) && secOff >= 0.f) ? secOff : 0.f;
                            // Outgoing ship bay weapons: VISUAL_FireCannon (4), VISUAL_FireEnergyBeam (5).
                            if ((vis == 4 || vis == 5) && uint32_t(rawShots.size()) < kMaxShots) {
                                RawShot rs{};
                                rs.visual = vis;
                                rs.secOff = age;
                                std::memcpy(rs.from, eff + 0x28, sizeof(rs.from));
                                std::memcpy(rs.to, eff + 0x78, sizeof(rs.to));
                                const bool fin = std::isfinite(rs.from[0]) && std::isfinite(rs.from[1]) && std::isfinite(rs.from[2]) &&
                                    std::isfinite(rs.to[0]) && std::isfinite(rs.to[1]) && std::isfinite(rs.to[2]);
                                const bool moved = rs.from[0] != rs.to[0] || rs.from[1] != rs.to[1] || rs.from[2] != rs.to[2];
                                if (fin && moved)
                                    rawShots.append(rs);
                                continue;
                            }
                            const bool isHit = (vis >= 1 && vis <= 3) || (vis >= 10 && vis <= 29);
                            if (!isHit)
                                continue;
                            RawImpact ri{};
                            ri.visual = vis;
                            ri.gain = readAt<float>(eff, 0x08);
                            ri.secOff = age;
                            ri.shield = readAt<quint8>(eff, 0x68) != 0;
                            ri.tmStart = readAt<qint64>(eff, 0x70);
                            double inter[3] = {}, orig[3] = {};
                            std::memcpy(inter, eff + 0x10, sizeof(inter));
                            std::memcpy(orig, eff + 0x28, sizeof(orig));
                            const bool hasInter = (inter[0] != 0.0 || inter[1] != 0.0 || inter[2] != 0.0);
                            const double* src = (ri.shield && hasInter) ? inter : (hasInter ? inter : orig);
                            ri.pos[0] = src[0];
                            ri.pos[1] = src[1];
                            ri.pos[2] = src[2];
                            if (std::isfinite(ri.pos[0]) && std::isfinite(ri.pos[1]) && std::isfinite(ri.pos[2]))
                                raw.append(ri);
                        }
                    }
                }
            }
        }
        // Populate live outgoing bay weapon shots (visible every frame while active in m_Effects).
        for (const RawShot& rs : qAsConst(rawShots)) {
            if (uint32_t(copy.shots.size()) >= kMaxShots)
                break;
            ShotEntry se;
            se.shot.id = uint32_t(copy.shots.size() + 1);
            se.shot.by = OSM_SHOT_BAY;
            se.shot.from[0] = float(rs.from[0]);
            se.shot.from[1] = float(rs.from[1]);
            se.shot.from[2] = float(rs.from[2]);
            se.shot.to[0] = float(rs.to[0]);
            se.shot.to[1] = float(rs.to[1]);
            se.shot.to[2] = float(rs.to[2]);
            se.shot.age = rs.secOff;
            se.attackerId = 0;
            copy.shots.append(se);
        }
        if (work->seenImpacts.size() > 512)
            work->seenImpacts.clear();
        for (const RawImpact& ri : qAsConst(raw)) {
            // Mirror active incoming impacts into copy.shots (attackerId unknown -> from[] strictly masked to to[]).
            if (uint32_t(copy.shots.size()) < kMaxShots) {
                ShotEntry se;
                se.shot.id = uint32_t(copy.shots.size() + 1);
                se.shot.by = OSM_SHOT_AT_SHIP;
                se.shot.from[0] = float(ri.pos[0]);
                se.shot.from[1] = float(ri.pos[1]);
                se.shot.from[2] = float(ri.pos[2]);
                se.shot.to[0] = float(ri.pos[0]);
                se.shot.to[1] = float(ri.pos[1]);
                se.shot.to[2] = float(ri.pos[2]);
                se.shot.age = ri.secOff;
                se.attackerId = 0;
                maskShotFromIfHidden(&se.shot, isAttackerVisibleNonHiding(copy, se));
                copy.shots.append(se);
            }

            QByteArray key;
            key.reserve(32);
            key.append(reinterpret_cast<const char*>(&ri.tmStart), sizeof(ri.tmStart));
            key.append(reinterpret_cast<const char*>(&ri.visual), sizeof(ri.visual));
            const int rx = int(std::llround(ri.pos[0]));
            const int ry = int(std::llround(ri.pos[1]));
            const int rz = int(std::llround(ri.pos[2]));
            key.append(reinterpret_cast<const char*>(&rx), sizeof(rx));
            key.append(reinterpret_cast<const char*>(&ry), sizeof(ry));
            key.append(reinterpret_cast<const char*>(&rz), sizeof(rz));
            if (work->seenImpacts.contains(key))
                continue;
            work->seenImpacts.insert(key);
            if (!work->impactsSeeded)
                continue;
            Impact imp;
            imp.at[0] = float(ri.pos[0]);
            imp.at[1] = float(ri.pos[1]);
            imp.at[2] = float(ri.pos[2]);
            imp.shield = ri.shield;
            imp.severity = std::min(std::max(std::isfinite(ri.gain) ? ri.gain : 0.5f, 0.f), 1.f);
            imp.tmStart = double(ri.tmStart);
            imp.index = uint32_t(copy.impacts.size());
            copy.impacts.append(imp);
        }
        work->impactsSeeded = true;
    }

    // API 1.2: Per-room air pressure from verified DaSc::m_AirPressures (QHash<QString, quint8>, 200 = 100%).
    // Falls back to life-support on/off when no per-room pressure entries are present.
    if (copy.aboard) {
        const float defaultAir = (s.has & OSM_HAS_ON) && (s.fitted & OSM_LIFE_SUPPORT)
            ? ((s.on & OSM_LIFE_SUPPORT) ? 1.f : 0.f)
            : 1.f;
        QHash<QString, float> airMap;
        QVector<QPair<QString, float>> airEntries;
        if (at.scAirLock && at.scAirPressures) {
            auto* airLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(reinterpret_cast<const char*>(ship) + at.scAirLock));
            const auto* airHash = reinterpret_cast<const QHash<QString, quint8>*>(reinterpret_cast<const char*>(ship) + at.scAirPressures);
            QReadLocker locker(airLock);
            for (auto it = airHash->constBegin(); it != airHash->constEnd() && uint32_t(airEntries.size()) < kMaxRooms * 2u; ++it) {
                const QString& k = it.key();
                const QString keyCopy(k.constData(), k.size());
                const float p = std::min(1.f, float(it.value()) / 200.f);
                airMap.insert(keyCopy, p);
                airEntries.append({keyCopy, p});
            }
        }
        for (const OsmTaggedPart& tp : qAsConst(design.taggedParts)) {
            if (!tp.is_room)
                continue;
            if (uint32_t(copy.rooms.size()) >= kMaxRooms)
                break;
            OsmRoom room = {};
            const QString fullGroup = QString::fromUtf8(tp.group).trimmed();
            const QString rawName = fullGroup.section(QLatin1Char('#'), 0, 0).trimmed();
            putText(room.name, rawName.isEmpty() ? QStringLiteral("Room %1").arg(tp.part) : rawName);
            if (!airMap.isEmpty()) {
                auto it = airMap.constFind(rawName);
                if (it == airMap.constEnd() && fullGroup != rawName)
                    it = airMap.constFind(fullGroup);
                if (it != airMap.constEnd())
                    room.air = it.value();
                else if (c.airPressure)
                    room.air = std::min(std::max(c.airPressure(ship, rawName), 0.f), 1.f);
                else
                    room.air = 0.f;
            } else {
                room.air = defaultAir;
            }
            copy.rooms.append(room);
        }
        if (copy.rooms.isEmpty() && !airEntries.isEmpty()) {
            std::sort(airEntries.begin(), airEntries.end(), [](const QPair<QString, float>& a, const QPair<QString, float>& b) {
                return a.first < b.first;
            });
            for (const auto& entry : qAsConst(airEntries)) {
                if (uint32_t(copy.rooms.size()) >= kMaxRooms)
                    break;
                OsmRoom room = {};
                putText(room.name, entry.first);
                room.air = entry.second;
                copy.rooms.append(room);
            }
        }
    }

    // API 1.2: Live repair part needs from DaVessel::m_Damage via AuDamage::PartsDamage.
    if (copy.aboard && at.vesselDamageLock && at.vesselDamage && c.partsDamage) {
        QHash<int, quint32> parts;
        {
            auto* dmgLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(reinterpret_cast<const char*>(ship) + at.vesselDamageLock));
            QReadLocker locker(dmgLock);
            c.partsDamage(reinterpret_cast<const char*>(ship) + at.vesselDamage, &parts);
        }
        if (!parts.isEmpty()) {
            QVector<int> keys = parts.keys().toVector();
            std::sort(keys.begin(), keys.end());
            void* const global = (c.gpAuGlobal) ? *c.gpAuGlobal : nullptr;
            for (int cid : qAsConst(keys)) {
                const quint32 count = parts.value(cid);
                if (count == 0)
                    continue;
                if (uint32_t(copy.repairNeeds.size()) >= kMaxNeeds)
                    break;
                OsmNeed need = {};
                QString name;
                if (c.commodityName && global)
                    name = c.commodityName(global, cid);
                putText(need.name, name.isEmpty() ? QStringLiteral("Part #%1").arg(cid) : name);
                need.count = count;
                copy.repairNeeds.append(need);
            }
        }
    }

    // API 1.1 extended telemetry defaults.
    s.target_shield_avg = -1.f; // never expose shield % unless OSM_TARGET_HAS_SHIELD is set
    if (c.inAtmosphere) {
        s.in_atmosphere = c.inAtmosphere(ship) ? 1u : 0u;
        s.has |= OSM_HAS_ALTITUDE;
    }
    if (c.gravity) {
        const double g = c.gravity(ship, 0.0);
        if (std::isfinite(g)) {
            s.gravity_fps2 = float(g);
            s.has |= OSM_HAS_ALTITUDE;
        }
    }
    if (c.hasFtlDrive && c.hasFtlDrive(ship)) {
        const bool hot = c.isAnyFtlHot && c.isAnyFtlHot(ship);
        const bool working = c.isAnyFtlWorking && c.isAnyFtlWorking(ship);
        // A6: OpenShores DaSc exposes hot (engaged) and working (ready), not distinct
        // charging/cooling sub-states; keep the clean mapping until client getters exist.
        s.ftl_state = hot ? OSM_FTL_ENGAGED : (working ? OSM_FTL_READY : OSM_FTL_OFF);
        s.ftl_charge = hot ? 1.f : (working ? 1.f : 0.f);
        if (c.ftlUnitsToEngage)
            s.ftl_power_need = c.ftlUnitsToEngage(ship);
        if (hideUnnamed && s.ftl_dest[0] != '\0')
            putText(s.ftl_dest, scrubUnnamedSystem(QString::fromUtf8(s.ftl_dest)));
        s.has |= OSM_HAS_FTL;
    }
    if (hideUnnamed && s.ftl_dest[0] != '\0')
        putText(s.ftl_dest, scrubUnnamedSystem(QString::fromUtf8(s.ftl_dest)));

    // API 1.3 trailing metadata (OSM_HAS_CREW_META). Populated strictly from verified names.h getters / builds.h offsets.
    bool hasCrewMeta = false;
    ShipFlagInputs fi;
    if (c.structure) {
        const int st = c.structure(ship);
        if (st >= 0) {
            s.ship_structure = uint32_t(st);
            fi.shipStructure = s.ship_structure;
            hasCrewMeta = true;
        }
    }
    if (c.empireId) {
        s.empire_id = c.empireId(ship);
        hasCrewMeta = true;
    }
    if (readCrewCapacity(ship, c.crewBerths, &s.crew_capacity))
        hasCrewMeta = true;
    if (c.stationTradeRange) {
        const float tr = c.stationTradeRange(ship);
        if (std::isfinite(tr) && tr >= 0.f) {
            s.trade_range_ft = tr;
            hasCrewMeta = true;
        }
    }
    if (c.cargoCapVol) {
        s.cargo_cap = float(c.cargoCapVol(ship));
        hasCrewMeta = true;
    }
    if (c.cargoUsedVol) {
        s.cargo_used = float(c.cargoUsedVol(ship));
        hasCrewMeta = true;
    }
    if (c.lockDesign && c.unlockDesign && c.designParts && (c.hasBar || c.hasPantry)) {
        struct DesignUnlockGuard
        {
            void (*unlock)(const void*) = nullptr;
            const void* shipPtr = nullptr;
            ~DesignUnlockGuard()
            {
                if (unlock && shipPtr)
                    unlock(shipPtr);
            }
        } unlockGuard{c.unlockDesign, ship};
        const void* designPtr = c.lockDesign(ship);
        if (designPtr) {
            const void* scParts = c.designParts(designPtr);
            if (scParts) {
                fi.hasBar = c.hasBar && c.hasBar(scParts);
                fi.hasPantry = c.hasPantry && c.hasPantry(scParts);
                hasCrewMeta = true;
            }
        }
    }
    fi.hasGravLs = (s.fitted & OSM_LIFE_SUPPORT) != 0;
    fi.onGround = onGroundNow;
    fi.inSpacecraft = inSc;
    if (copy.aboard) {
        const DaPerson* const p = player();
        if (p && c.parent) {
            fi.directlyAboard = (c.parent(p) == static_cast<const void*>(ship));
        } else if (p && at.atomParentId && at.atomId) {
            fi.directlyAboard = (readAt<uint32_t>(p, at.atomParentId) == readAt<uint32_t>(ship, at.atomId));
        }
    }
    // The ship's place in the ship that carries it, or on the world that it flies over or stands on; then parent_ship stays 0.
    if (readShipToParent(ship, inSc, c.types, c.parent, at.atomId, at.atomPosLock, at.atomPosMatrix, s.to_parent, parentAtomOut))
        hasCrewMeta = true;
    s.ship_flags = resolveShipFlags(fi);
    if (hasCrewMeta || s.ship_flags != 0)
        s.has |= OSM_HAS_CREW_META;

    // Strict anti-cheat gating: OSM_HAS_TARGET and OSM_HAS_WEAPONS are ONLY populated when aboard and seated.
    const bool isSeated = isPlayerSeated(copy);
    if (isSeated) {
        if (c.weaponBays && c.turrets) {
            s.bays_total = uint32_t(std::max(0, c.weaponBays(ship)));
            if (c.weaponBayIds && c.weaponBayCanFire) {
                QList<unsigned short> ids;
                c.weaponBayIds(ship, ids);
                uint32_t ready = 0;
                uint32_t bayNum = 0;
                for (unsigned short bayId : qAsConst(ids)) {
                    const bool canFire = c.weaponBayCanFire(ship, bayId);
                    if (canFire)
                        ++ready;
                    if (uint32_t(copy.weapons.size()) < kMaxWeapons) {
                        OsmWeapon w = {};
                        w.part = bayId;
                        w.kind = OSM_WEAPON_BAY;
                        w.number = ++bayNum;
                        w.state = canFire ? OSM_WEAPON_READY : OSM_WEAPON_OFF;
                        if (const SystemPart* const sp = placeOf(design.systems, OSM_SYSTEM_WEAPON, bayId))
                            std::copy(sp->middle, sp->middle + 3, w.at);
                        copy.weapons.append(w);
                    }
                }
                s.bays_ready = ready;
            } else {
                s.bays_ready = s.bays_total;
            }
            s.turrets_total = uint32_t(std::max(0, c.turrets(ship)));
            // API 1.2: Populate turret weapon entries from design parts and crew occupancy.
            uint32_t turretNum = 0;
            for (const SystemPart& sp : qAsConst(design.systems)) {
                if (systemOfType(sp.type) != OSM_SYSTEM_TURRET)
                    continue;
                if (uint32_t(copy.weapons.size()) >= kMaxWeapons)
                    break;
                OsmWeapon w = {};
                w.part = sp.part;
                w.kind = OSM_WEAPON_TURRET;
                w.number = ++turretNum;
                std::copy(sp.middle, sp.middle + 3, w.at);
                bool broken = false;
                for (const OsmSystem& sys : qAsConst(copy.systems)) {
                    if (sys.kind == OSM_SYSTEM_TURRET && sys.part == sp.part) {
                        broken = !(sys.left > 0.f);
                        break;
                    }
                }
                if (broken) {
                    w.state = OSM_WEAPON_BROKEN;
                } else {
                    bool manned = false;
                    for (const OsmStation& st : qAsConst(copy.stations)) {
                        if (st.kind == OSM_STATION_TURRET && st.part == sp.part && st.who != OSM_NOBODY) {
                            manned = true;
                            break;
                        }
                    }
                    w.state = manned ? OSM_WEAPON_READY : OSM_WEAPON_OFF;
                }
                copy.weapons.append(w);
            }
            // A7: Derive turrets_ready from populated weapon entries when turret states are available.
            uint32_t turretWeapons = 0;
            uint32_t turretReady = 0;
            for (const OsmWeapon& w : qAsConst(copy.weapons)) {
                if (w.kind == OSM_WEAPON_TURRET) {
                    ++turretWeapons;
                    if (w.state == OSM_WEAPON_READY)
                        ++turretReady;
                }
            }
            s.turrets_ready = turretWeapons > 0 ? turretReady : s.turrets_total;
            // A7: DaMissile::TxUpdate does not transmit target IDs. When missile velocity vectors
            // are known, count only OSM_ENEMY missiles flagged OSM_COMES_AT_US; otherwise fall back
            // to counting all OSM_ENEMY missiles.
            uint32_t enemyMissiles = 0;
            uint32_t incomingMissiles = 0;
            bool hasMissileVel = false;
            for (const OsmContact& k : qAsConst(copy.contacts)) {
                if (k.kind == OSM_CONTACT_MISSILE && k.stance == OSM_ENEMY) {
                    ++enemyMissiles;
                    if (k.velocity_fps[0] != 0.f || k.velocity_fps[1] != 0.f || k.velocity_fps[2] != 0.f)
                        hasMissileVel = true;
                    if (k.flags & OSM_COMES_AT_US)
                        ++incomingMissiles;
                }
            }
            s.incoming_missiles = hasMissileVel ? incomingMissiles : enemyMissiles;
            s.has |= OSM_HAS_WEAPONS;
        }
        for (const OsmContact& k : copy.contacts) {
            if (k.flags & OSM_LOCKED_ON) {
                s.target_id = k.id;
                s.target_range_ft = float(std::sqrt(double(k.at[0]) * double(k.at[0]) + double(k.at[1]) * double(k.at[1]) + double(k.at[2]) * double(k.at[2])));
                s.target_stance = k.stance;
                s.target_shield_avg = -1.f;
                s.has |= OSM_HAS_TARGET;
                break;
            }
        }
    }
    return copy;
}

} // namespace ship
