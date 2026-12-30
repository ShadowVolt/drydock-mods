// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): how a sensor station scans.
#include "contacts.h"

#include "calls.h"
#include "modlimits.h"
#include "privacy.h"

#include <QElapsedTimer>
#include <QReadWriteLock>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>

namespace {

// AuEmpireIdHash (global/core/auhash.h:22-30). Written the same, so that the compiler lays the map out the same.
class EmpireIdHash
{
public:
    size_t operator()(const quint32& o) const { return std::hash<unsigned int>()(o); }
};
enum Stance { Friend, Neutral, Enemy, Empire, Vassal }; // POLITICAL_STANCE (util/audef.h:562-569)
using StanceCache = std::unordered_map<quint32, Stance, EmpireIdHash>;

// AuSensorBlipList: a table of virtual functions, then an std::list of pointers (atom/systems/ausensorblip.h:481-494; Binding checks it).
struct BlipList
{
    const void* table;
    struct Node
    {
        Node *next, *previous;
        const void* blip;
    };
    Node *first, *last;
    size_t size;

    BlipList() : table(nullptr), first(end()), last(end()), size(0) {}
    BlipList(const BlipList&) = delete;
    BlipList& operator=(const BlipList&) = delete;
    Node* end() { return reinterpret_cast<Node*>(&first); }
    const Node* end() const { return reinterpret_cast<const Node*>(&first); }
};

// AuSensorBlip::TYPE, those that are told apart here.
enum BlipType {
    Aircraft = 1, Animal, Avatar, Boat, Citizen, Crewman, GasGiant, GroundVehicle, Titan, Moon, Officer, Passenger, Planet, Ring, RingSection, SpacecraftHiding, Station, StationShielded,
    Spaceship, SpaceshipShielded, StarCompanion, StarPrimary, Starship, StarshipShielded, TransporterSpacecraft, TransporterStation, Troop, BlackHole, Missile, Beacon, Anomaly, BdBase, BdBaseHQ,
    BdCapitolCity, BdCapitolEmpire, BdCapitolSector, BdCity, TransporterBd, BdCapitolGalaxy, NeutronStarPrimary, NeutronStarCompanion, Asteroid, Planetoid, BlipTypes
};

constexpr double kNameAgain = 10;      // seconds
constexpr qint64 kNamingNs = 200000;   // for names, in one scan
constexpr int kMostNames = 4000;
const char* const kUnknown = "Unidentified Contact"; // dasc.cpp:10285

// The game puts the quality behind a name: "%1 Q%2" (atom/systems/ausensorblip.cpp:2494-2497).
QString withoutQuality(const QString& name)
{
    int i = name.size();
    while (i > 0 && name.at(i - 1).isDigit())
        --i;
    return i >= 2 && i < name.size() && name.at(i - 1) == QLatin1Char('Q') && name.at(i - 2) == QLatin1Char(' ') ? name.left(i - 2) : name;
}

} // namespace

namespace ship {

uint32_t contactKind(int blipType, bool* shieldsUp, bool* hides)
{
    *shieldsUp = blipType == StationShielded || blipType == SpaceshipShielded || blipType == StarshipShielded;
    *hides = blipType == SpacecraftHiding;
    switch (blipType) {
    case SpacecraftHiding:
    case Spaceship:
    case SpaceshipShielded:
    case Starship:
    case StarshipShielded:
        return OSM_CONTACT_SHIP;
    case Station:
    case StationShielded:
        return OSM_CONTACT_STATION;
    case Missile:
        return OSM_CONTACT_MISSILE;
    case Avatar:
    case Citizen:
    case Crewman:
    case Officer:
    case Passenger:
    case Troop:
        return OSM_CONTACT_PERSON;
    case Aircraft:
    case Boat:
    case GroundVehicle:
        return OSM_CONTACT_VEHICLE;
    case Animal:
        return OSM_CONTACT_ANIMAL;
    case BdBase:
    case BdBaseHQ:
    case BdCapitolCity:
    case BdCapitolEmpire:
    case BdCapitolSector:
    case BdCapitolGalaxy:
    case BdCity:
        return OSM_CONTACT_BUILDING;
    case GasGiant:
    case Titan:
    case Moon:
    case Planet:
    case Planetoid:
    case Ring:
    case RingSection:
        return OSM_CONTACT_PLANET;
    case StarPrimary:
    case StarCompanion:
    case BlackHole:
    case NeutronStarPrimary:
    case NeutronStarCompanion:
        return OSM_CONTACT_STAR;
    case Asteroid:
        return OSM_CONTACT_ASTEROID;
    default: // a beacon, an anomaly, a transporter room
        return OSM_CONTACT_OTHER;
    }
}

void filterHiddenContacts(QVector<OsmContact>* contacts, uint32_t source)
{
    if (!contacts || source == 1)
        return;
    contacts->erase(std::remove_if(contacts->begin(), contacts->end(),
        [](const OsmContact& c) { return (c.flags & OSM_HIDES) != 0; }),
        contacts->end());
}

bool missileComesAtShip(const float at[3], const float velocity_fps[3], float maxMissFt)
{
    if (!at || !velocity_fps || maxMissFt <= 0.f)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(at[i]) || !std::isfinite(velocity_fps[i]))
            return false;

    const float vx = velocity_fps[0];
    const float vy = velocity_fps[1];
    const float vz = velocity_fps[2];
    const float speedSq = vx * vx + vy * vy + vz * vz;
    if (speedSq <= 1e-6f)
        return false;

    const float toShipX = -at[0];
    const float toShipY = -at[1];
    const float toShipZ = -at[2];
    const float dot = toShipX * vx + toShipY * vy + toShipZ * vz;
    if (dot <= 0.f)
        return false;

    const float t = dot / speedSq;
    const float cx = at[0] + vx * t;
    const float cy = at[1] + vy * t;
    const float cz = at[2] + vz * t;
    const float missSq = cx * cx + cy * cy + cz * cz;
    return missSq < maxMissFt * maxMissFt;
}

void classifyMissileContact(OsmContact* contact, float maxMissFt)
{
    if (!contact || contact->kind != OSM_CONTACT_MISSILE)
        return;
    if (contact->stance == OSM_OWN)
        contact->flags |= OSM_IS_OURS;
    if (missileComesAtShip(contact->at, contact->velocity_fps, maxMissFt))
        contact->flags |= OSM_COMES_AT_US;
}

void scrubContactName(OsmContact* contact, bool hideUnnamedSystems)
{
    if (!contact || !hideUnnamedSystems)
        return;
    if (contact->kind != OSM_CONTACT_PLANET && contact->kind != OSM_CONTACT_STAR)
        return;
    if (contact->name[0] == '\0')
        return;
    putText(contact->name, scrubUnnamedSystem(QString::fromUtf8(contact->name)));
}

struct Contacts::Blip
{
    const void* object; // good for as long as the list it is in
    OsmContact contact;
    int type;
    double distance;
};

Contacts::Contacts(const Binding& game) : m_game(game)
{
    take(game, m_sensorsWork, names::kSensorsWorking);
    take(game, m_environment, names::kFindEnvironmentAtom);
    take(game, m_transform, names::kEnvTransform);
    take(game, m_empire, names::kEmpireId);
    take(game, m_domain, names::kGunnerDomain);
    take(game, m_range, names::kSensorRange);
    take(game, m_find, names::kFindIdRecursive);
    take(game, m_copyList, names::kBlipListCopy);
    take(game, m_destroyList, names::kBlipListDestroy);
    take(game, m_cast, names::kDynamicCast);
    take(game, m_stationType, names::kStationType);
    take(game, m_sensorStationType, names::kSensorStationType);
    m_scanEntry = game.slotOf(names::kAtomTable, names::kAtomSensorScan);
    m_nameEntry = game.slotOf(names::kAtomTable, names::kAtomName);
    m_blipStance = game.slotOf(names::kBlipTable, names::kBlipStance);
    m_blipLockedOn = game.slotOf(names::kBlipTable, names::kBlipLockedOn);
    m_blipFar = game.slotOf(names::kBlipTable, names::kBlipStarOrPlanet);
    m_blipType = game.slotOf(names::kSpaceshipBlipTable, names::kSpaceshipBlipType);
    m_blipName = game.slotOf(names::kSpaceshipBlipTable, names::kSpaceshipBlipName);
    m_blipLines = game.slotOf(names::kSpaceshipBlipTable, names::kSpaceshipBlipLines);
    m_canScan = m_sensorsWork && m_environment && m_transform && m_empire && m_domain && m_range && m_copyList && m_destroyList && game.at().blipAtom && game.at().blipPlace;
    for (const int entry : {m_scanEntry, m_blipStance, m_blipLockedOn, m_blipFar, m_blipType, m_blipName})
        m_canScan = m_canScan && entry >= 0;
}

QVector<OsmContact> Contacts::of(const DaSc* ship, const Crew& crew, const QVector<OsmStation>& stations, double now, uint32_t* source, bool hideUnnamedSystems)
{
    if (!m_canScan || !m_sensorsWork(ship)) {
        m_last.clear();
        m_lastSource = 0;
    } else if (now >= m_next) {
        QElapsedTimer took;
        took.start();
        m_last = scan(ship, crew, stations, now, &m_lastSource, hideUnnamedSystems);
        m_next = now + double(took.nsecsElapsed()) * 50e-9;
    }
    *source = m_lastSource;
    QVector<OsmContact> out = m_last;
    if (hideUnnamedSystems)
        for (OsmContact& c : out)
            scrubContactName(&c, true);
    return out;
}

QVector<OsmContact> Contacts::scan(const DaSc* ship, const Crew& crew, const QVector<OsmStation>& stations, double now, uint32_t* source, bool hideUnnamedSystems)
{
    *source = 0;
    const DaPerson* const viewer = player();
    const void* const environment = m_environment(ship);
    if (!viewer || !environment)
        return {};

    // Lists that the game fills in have to be the game's own: a copy of an empty one is.
    struct Held
    {
        alignas(16) unsigned char bytes[sizeof(BlipList)];
        void (*destroy)(void*);
        Held(const Contacts& c, const void* from) : destroy(c.m_destroyList) { c.m_copyList(bytes, from); }
        ~Held() { destroy(bytes); }
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
    };
    const BlipList empty;
    Held around(*this, &empty);

    // DpStationSensor::Rx, but for the empire (contacts.h), and with a weapon range of 0: that is used for nothing but a note in the ships
    // that are in it (dasc.cpp:10266-10272).
    Matrix place;
    m_transform(&place, ship);
    const Point at = {place.m[12], place.m[13], place.m[14]};
    const quint32 id = readAt<quint32>(ship, m_game.at().atomId), none = 0;
    quint32 world = 0;
    const int domain = m_domain(ship, &world);
    const float range = m_range(ship);
    {
        StanceCache stances;
        using Scan = void (*)(const void* atom, void* blips, const Point* at, const quint32* id, quint32 empire, int domain, const quint32* world, float range, float weaponRange, int content,
            const quint32* lockedOn, StanceCache* stances);
        entryOf<Scan>(environment, m_scanEntry)(environment, around.bytes, &at, &id, m_empire(viewer), domain, &world, range, 0.f, 0x0001, &none, &stances);
    }
    QVector<Blip> found = read(around.bytes, hideUnnamedSystems);

    // From the environment's frame to the ship's: the ship is turned and moved, never scaled.
    const auto toShip = [&place, &at](Blip* b, const Point& p) {
        const double d[3] = {p.x - at.x, p.y - at.y, p.z - at.z};
        for (int i = 0; i < 3; ++i)
            b->contact.at[i] = float(d[0] * place.m[4 * i] + d[1] * place.m[4 * i + 1] + d[2] * place.m[4 * i + 2]);
        b->distance = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    };
    const auto placeAll = [&](QVector<Blip>* blips) {
        for (Blip& b : *blips)
            toShip(&b, readAt<Point>(b.object, m_game.at().blipPlace));
    };
    placeAll(&found);
    // Stars and planets are seen from anywhere, all else as far as the sensors reach (ausensorblip.h:249-254, dpstationsensor.cpp:1471).
    const auto isTooFar = [&](const Blip& b) { return b.distance > double(range) && !entryOf<bool (*)(const void*)>(b.object, m_blipFar)(b.object); };
    found.erase(std::remove_if(found.begin(), found.end(), isTooFar), found.end());
    *source = 2;

    // The station's own list, for the player who sits there: what of it the scan has too stays as the scan has it, as that is newer and has names.
    std::unique_ptr<Held> own;
    const uint16_t station = crew.stationOf(viewer);
    const bool isSensors = std::any_of(stations.cbegin(), stations.cend(), [station](const OsmStation& s) {
        return s.part == station && (s.kind == OSM_STATION_SENSORS || s.kind == OSM_STATION_COMMAND);
    });
    const Offsets& places = m_game.at();
    if (station && isSensors && places.console && places.consoleLock && places.stationBlips && places.stationLock && m_cast && m_stationType && m_sensorStationType) {
        const auto lockAt = [](const void* object, int offset) { return reinterpret_cast<QReadWriteLock*>(const_cast<char*>(static_cast<const char*>(object)) + offset); };
        const QReadLocker console(lockAt(viewer, places.consoleLock));
        const void* const any = readAt<const void*>(viewer, places.console);
        const void* const sensors = any ? m_cast(any, m_stationType, m_sensorStationType, -1) : nullptr;
        if (sensors) {
            const QReadLocker blips(lockAt(sensors, places.stationLock));
            own.reset(new Held(*this, static_cast<const char*>(sensors) + places.stationBlips));
        }
    }
    if (own) {
        QVector<Blip> listed = read(own->bytes, hideUnnamedSystems);
        placeAll(&listed);
        QHash<quint32, int> scanned;
        for (int i = 0; i < found.size(); ++i)
            scanned.insert(found[i].contact.id, i);
        for (Blip& b : listed) {
            const auto it = scanned.constFind(b.contact.id);
            if (it != scanned.constEnd())
                b = found[*it];
            else
                b.object = nullptr; // it has no name to ask for
        }
        *source = 1;
        found = listed;
    }

    found.erase(std::remove_if(found.begin(), found.end(), [id](const Blip& b) { return b.contact.id == id; }), found.end());
    std::sort(found.begin(), found.end(), [](const Blip& a, const Blip& b) { return a.distance < b.distance; });
    if (found.size() > limits::kContacts)
        found.resize(limits::kContacts);
    nameThem(&found, environment, now, *source, hideUnnamedSystems);

    QVector<OsmContact> out;
    out.reserve(found.size());
    for (const Blip& b : qAsConst(found)) {
        OsmContact c = b.contact;
        if (c.kind == OSM_CONTACT_MISSILE)
            classifyMissileContact(&c);
        scrubContactName(&c, hideUnnamedSystems);
        out.append(c);
    }
    filterHiddenContacts(&out, *source);
    return out;
}

QVector<Contacts::Blip> Contacts::read(const void* list, bool hideUnnamedSystems) const
{
    Q_UNUSED(hideUnnamedSystems);
    const BlipList& blips = *static_cast<const BlipList*>(list);
    QVector<Blip> out;
    out.reserve(int(std::min(blips.size, size_t(4096))));
    for (const BlipList::Node* n = blips.first; n != blips.end(); n = n->next) {
        const void* const blip = n->blip;
        Blip b = {};
        b.object = blip;
        b.type = entryOf<int (*)(const void*)>(blip, m_blipType)(blip);
        bool shieldsUp = false, hides = false;
        b.contact.kind = contactKind(b.type, &shieldsUp, &hides);
        if (hides)
            continue;
        b.contact.id = readAt<quint32>(blip, m_game.at().blipAtom);
        if (b.type == Anomaly) // it goes by the id of its planet
            b.contact.id = ~b.contact.id;
        switch (b.contact.kind) {
        case OSM_CONTACT_OTHER:
        case OSM_CONTACT_PLANET:
        case OSM_CONTACT_STAR:
        case OSM_CONTACT_ASTEROID:
            break; // nobody's: the game says neutral of them
        default:
            switch (entryOf<Stance (*)(const void*)>(blip, m_blipStance)(blip)) {
            case Empire:
                b.contact.stance = OSM_OWN;
                break;
            case Friend:
            case Vassal:
                b.contact.stance = OSM_FRIEND;
                break;
            case Neutral:
                b.contact.stance = OSM_NEUTRAL;
                break;
            case Enemy:
                b.contact.stance = OSM_ENEMY;
                break;
            }
        }
        if (shieldsUp)
            b.contact.flags |= OSM_SHIELDS_UP;
        if (entryOf<bool (*)(const void*)>(blip, m_blipLockedOn)(blip))
            b.contact.flags |= OSM_LOCKED_ON;
        if (b.contact.kind == OSM_CONTACT_MISSILE)
            classifyMissileContact(&b.contact);
        // API 1.2 fields default to 0 until blip velocity / plane offsets are bound.
        out.append(b);
    }
    return out;
}

// What a ship is called is asked each time, as its cloak can take the name away; the rest is kept, and new ones are asked for kNamingNs at the most, the nearest first.
void Contacts::nameThem(QVector<Blip>* blips, const void* environment, double now, uint32_t source, bool hideUnnamedSystems)
{
    if (m_names.size() > kMostNames)
        m_names.clear();
    QElapsedTimer took;
    took.start();
    for (int idx = 0; idx < blips->size();) {
        Blip& b = (*blips)[idx];
        if (!b.object) {
            ++idx;
            continue;
        }
        const bool isShip = b.contact.kind == OSM_CONTACT_SHIP || b.contact.kind == OSM_CONTACT_STATION;
        const auto screenName = [&] { return withoutQuality(entryOf<QString (*)(const void*)>(b.object, m_blipName)(b.object)); };
        QString seen;
        if (isShip) {
            seen = screenName();
            if (seen == QLatin1String(kUnknown)) {
                // A8: Only the sensor station's own list (source == 1) may expose OSM_HIDES contacts.
                if (source != 1) {
                    blips->remove(idx);
                    continue;
                }
                b.contact.flags |= OSM_HIDES;
                putText(b.contact.name, seen);
                ++idx;
                continue;
            }
        }
        Named& known = m_names[b.contact.id];
        const bool isNew = known.at == 0 || known.type != b.type || known.seen != seen;
        if ((isNew || now - known.at > kNameAgain) && took.nsecsElapsed() < kNamingNs) {
            known = Named();
            known.type = b.type;
            known.seen = seen;
            known.at = std::max(now, 1e-9);
            if (isShip) {
                known.name = seen;
                // The type, the name, the class, and more (ausensorblip.cpp:2499-2530).
                if (m_blipLines >= 0)
                    known.line = entryOf<QStringList (*)(const void*, const void*)>(b.object, m_blipLines)(b.object, environment).value(2);
                if (known.line.startsWith(QLatin1Char(' '))) // " class": its design has no name
                    known.line.clear();
            } else if (b.contact.kind == OSM_CONTACT_PLANET || b.contact.kind == OSM_CONTACT_STAR) {
                // The blip says "Planet"; its own name is the atom's.
                const void* const atom = m_find && m_nameEntry >= 0 ? m_find(environment, &b.contact.id) : nullptr;
                if (atom)
                    known.name = entryOf<QString (*)(const void*)>(atom, m_nameEntry)(atom);
            } else if (b.contact.kind != OSM_CONTACT_ASTEROID) { // the game has only its number
                known.name = screenName();
            }
        } else if (isNew) {
            // Its turn comes at one of the next scans. A ship's name is there already.
            if (isShip)
                putText(b.contact.name, seen);
            ++idx;
            continue;
        }
        const bool shouldScrub = hideUnnamedSystems && (b.contact.kind == OSM_CONTACT_PLANET || b.contact.kind == OSM_CONTACT_STAR);
        putText(b.contact.name, shouldScrub ? scrubUnnamedSystem(known.name) : known.name);
        putText(b.contact.line, known.line);
        ++idx;
    }
}

} // namespace ship
