// SPDX-License-Identifier: MIT
#include "starmap.h"

#include "core/binding.h"
#include "privacy.h"

#include <QElapsedTimer>
#include <QImage>
#include <QMutexLocker>
#include <QReadWriteLock>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace game {

namespace {

// Verified OpenShores 2.0.9.1 / 2.0.9.6 AuClientGlobal offsets.
constexpr size_t kStarMapOffset = 0x690;
constexpr size_t kStarMapLockOffset = 0x6d0;
constexpr const char* kGlobalSym = "gp_AuGlobal";
constexpr const char* kParentSectorSym = "_ZNK6DaAtom16FindParentSectorEv";
constexpr const char* kRelativeToSym = "_ZNK6DaAtom27GetLocationRelativeToParentER7AuPointPKS_";
constexpr const char* kGalaxyRadiusSym = "_ZN8DaGalaxy6RadiusEN5AuDef6GALAXYE";
constexpr const char* kGalaxyCoreSym = "_ZN8DaGalaxy10CoreRadiusEN5AuDef6GALAXYE";

// Verified libstdc++ std::unordered_map / AuStarMap* node offsets (Windows 2.0.9.1/2.0.9.6 & Linux 2.0.9.1).
constexpr size_t kMaxSectorsWalk = 4096;
constexpr size_t kMaxWormholesPerSystem = 256;
constexpr size_t kMapBeforeBeginNxt = 0x10;
constexpr size_t kSectorGalaxy = 0x10;
constexpr size_t kSectorLoc = 0x18;
constexpr size_t kSectorSystemsNxt = 0x48;
constexpr size_t kSystemId = 0x08;
constexpr size_t kSystemCitiesNxt = 0x20;
constexpr size_t kSystemInfoBits = 0x50;
constexpr size_t kSystemLoc = 0x58;
constexpr size_t kSystemName = 0x70;
constexpr size_t kSystemWormholes = 0xb0;

// DaSc::m_WaypointLock and m_aWaypoints, a QVector<DeWaypoint> (Linux 2.0.9.6). A waypoint begins with the id of its system.
constexpr size_t kShipWaypointLock = 0xa60;
constexpr size_t kShipWaypoints = 0xa68;

// The client's pictures of its galaxies, in the order of AuDef::GALAXY. It places its stars by them.
constexpr const char* kGalaxies[] = {"AndromedaRising", "BlackHole", "Core", "CrownOfOthon", "DyrathonsRetreat", "EdgeOfTheRift", "FallasEmbrace",
    "FallenLegionsOfMuturon", "HeartOfVictorus", "HouseZanathar", "IndigoSea", "InkarBorderRegion", "MuturonEncounter", "RansuulsFlamingSword", "SevenTen",
    "ShoresOfHazeron", "ThustrasEye", "VeilOfTargoss", "VreenoxEclipse", "VulcansForge", "MilkyWay"};
constexpr int kGalaxyPictureDim = 1024; // larger ones are made smaller

constexpr double kReadEvery = 2;      // seconds
constexpr double kShareOfTime = 1e-7; // for reading the map: a hundredth, from nanoseconds

constexpr uint8_t kInfoExplored = 0x01;
constexpr uint8_t kInfoEmptySystem = 0x02;
constexpr uint8_t kInfoCoreBlackHole = 0x08;

template <typename T> T readField(const char* base, size_t off)
{
    T v{};
    std::memcpy(&v, base + off, sizeof(T));
    return v;
}

uint64_t fnv1aMix(uint64_t h, const void* data, size_t n)
{
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

void writeCStringUtf8(char (&dst)[64], const QString& text)
{
    const QByteArray utf8 = text.toUtf8();
    int n = utf8.size();
    if (n > 63) {
        n = 63;
        while (n > 0 && (static_cast<unsigned char>(utf8.at(n)) & 0xc0u) == 0x80u)
            --n;
    }
    std::memset(dst, 0, sizeof(dst));
    if (n > 0)
        std::memcpy(dst, utf8.constData(), size_t(n));
}

QString readCStringUtf8(const char (&src)[64])
{
    const size_t n = strnlen(src, sizeof(src));
    return QString::fromUtf8(src, int(n));
}

} // namespace

StarMap::~StarMap()
{
    if (m_galaxyLoader.joinable())
        m_galaxyLoader.join();
}

void StarMap::setHideUnnamedSystems(bool hide)
{
    QMutexLocker locked(&m_lock);
    m_hideUnnamed = hide;
}

void StarMap::setDataForTest(uint32_t version, QVector<OsmMapStar> stars, QVector<OsmMapLane> lanes)
{
    if (stars.size() > int(kMaxStars))
        stars.resize(int(kMaxStars));
    if (lanes.size() > int(kMaxLanes))
        lanes.resize(int(kMaxLanes));
    QMutexLocker locked(&m_lock);
    m_version = version;
    m_stars = std::move(stars);
    m_lanes = std::move(lanes);
}

void StarMap::setRouteForTest(OsmShip ship, QVector<uint32_t> starIds)
{
    if (starIds.size() > int(kMaxRouteStars))
        starIds.resize(int(kMaxRouteStars));
    QMutexLocker locked(&m_lock);
    m_routes.insert(ship, std::move(starIds));
}

void StarMap::setHereForTest(OsmShip ship, const float at[3], uint32_t selectedStar)
{
    HereEntry entry;
    if (at) {
        entry.at[0] = at[0];
        entry.at[1] = at[1];
        entry.at[2] = at[2];
    }
    entry.selectedStar = selectedStar;
    QMutexLocker locked(&m_lock);
    m_here.insert(ship, entry);
}

void StarMap::setGalaxyForTest(uint32_t w, uint32_t h, float radiusPc, float corePc, QByteArray rgba)
{
    QMutexLocker locked(&m_lock);
    const uint64_t need = uint64_t(w) * uint64_t(h) * 4ull;
    if (w == 0 || h == 0 || w > kMaxGalaxyDim || h > kMaxGalaxyDim || need > kMaxGalaxyBytes || uint64_t(rgba.size()) < need) {
        m_hasGalaxy = false;
        m_galaxyW = 0;
        m_galaxyH = 0;
        m_radiusPc = 0.f;
        m_corePc = 0.f;
        m_galaxyRgba.clear();
        return;
    }
    m_hasGalaxy = true;
    m_galaxyW = w;
    m_galaxyH = h;
    m_radiusPc = radiusPc;
    m_corePc = corePc;
    m_galaxyRgba = rgba.left(int(need));
}

void StarMap::bind(const Binding& game)
{
    QMutexLocker locked(&m_lock);
    const Build* build = game.build();
    const QString label = build ? QString::fromLatin1(build->label) : QString();
    m_bound = (build != nullptr);
    m_isVerifiedClient = label.contains(QLatin1String("2.0.9.1")) || label.contains(QLatin1String("2.0.9.6"));
    m_gpAuGlobal = reinterpret_cast<void**>(game.fn(kGlobalSym));
    m_parentSector = reinterpret_cast<const void* (*)(const void*)>(game.fn(kParentSectorSym));
    m_relativeTo = reinterpret_cast<void (*)(const void*, double*, const void*)>(game.fn(kRelativeToSym));
    m_atomId = build ? game.at().atomId : 0;
#ifdef __linux__
    m_knowsWaypoints = label.contains(QLatin1String("2.0.9.6"));
#endif
    m_galaxyRadius = reinterpret_cast<double (*)(int)>(game.fn(kGalaxyRadiusSym));
    m_galaxyCore = reinterpret_cast<double (*)(int)>(game.fn(kGalaxyCoreSym));
}

bool StarMap::applyRawStarMapData(const void* starMapData, int onlyGalaxy)
{
    if (!starMapData)
        return false;

    struct ParsedStar
    {
        OsmMapStar star;
        uint8_t galaxy;
        double pos[3];
    };
    struct PendingWormhole
    {
        uint32_t fromId;
        uint8_t galaxy;
        bool explored;
        double destPos[3];
    };

    QVector<ParsedStar> parsedStars;
    QVector<PendingWormhole> pendingLinks;

    const char* sectorNode = readField<const char*>(static_cast<const char*>(starMapData), kMapBeforeBeginNxt);
    size_t sectorsVisited = 0;
    while (sectorNode && sectorsVisited < kMaxSectorsWalk && uint32_t(parsedStars.size()) < kMaxStars) {
        ++sectorsVisited;
        const uint8_t galaxy = readField<uint8_t>(sectorNode, kSectorGalaxy);
        if (onlyGalaxy >= 0 && galaxy != onlyGalaxy) {
            sectorNode = readField<const char*>(sectorNode, 0);
            continue;
        }
        double secLoc[3] = {};
        std::memcpy(secLoc, sectorNode + kSectorLoc, sizeof(secLoc));
        const bool secFinite = std::isfinite(secLoc[0]) && std::isfinite(secLoc[1]) && std::isfinite(secLoc[2]);

        const char* sysNode = readField<const char*>(sectorNode, kSectorSystemsNxt);
        size_t systemsInSector = 0;
        while (sysNode && systemsInSector < kMaxStars && uint32_t(parsedStars.size()) < kMaxStars) {
            ++systemsInSector;
            if (secFinite) {
                double sysLoc[3] = {};
                std::memcpy(sysLoc, sysNode + kSystemLoc, sizeof(sysLoc));
                if (std::isfinite(sysLoc[0]) && std::isfinite(sysLoc[1]) && std::isfinite(sysLoc[2])) {
                    const uint32_t sysId = readField<uint32_t>(sysNode, kSystemId);
                    const uint8_t info = readField<uint8_t>(sysNode, kSystemInfoBits);
                    const bool hasCity = readField<const char*>(sysNode, kSystemCitiesNxt) != nullptr;
                    const auto* namePtr = reinterpret_cast<const QString*>(sysNode + kSystemName);

                    ParsedStar ps{};
                    ps.galaxy = galaxy;
                    ps.pos[0] = secLoc[0] + sysLoc[0];
                    ps.pos[1] = secLoc[1] + sysLoc[1];
                    ps.pos[2] = secLoc[2] + sysLoc[2];
                    ps.star.id = sysId;
                    ps.star.flags = 0;
                    if (info & kInfoExplored)
                        ps.star.flags |= OSM_STAR_EXPLORED;
                    if (info & kInfoEmptySystem)
                        ps.star.flags |= OSM_STAR_EMPTY;
                    if (info & kInfoCoreBlackHole)
                        ps.star.flags |= OSM_STAR_BLACK_HOLE;
                    if (hasCity)
                        ps.star.flags |= OSM_STAR_CITY;
                    ps.star.at[0] = float(ps.pos[0]);
                    ps.star.at[1] = float(ps.pos[1]);
                    ps.star.at[2] = float(ps.pos[2]);
                    if (namePtr && namePtr->size() > 0 && namePtr->size() < 256)
                        writeCStringUtf8(ps.star.name, QString(namePtr->constData(), namePtr->size()));
                    parsedStars.append(ps);

                    // QList<AuStarMapWormhole> stores pointers to 32-byte heap entries (ep@+0, vec@+8).
                    const char* whListData = readField<const char*>(sysNode, kSystemWormholes);
                    if (whListData && uint32_t(pendingLinks.size()) < kMaxLanes * 2u) {
                        const int begin = readField<int>(whListData, 8);
                        const int end = readField<int>(whListData, 12);
                        const int count = end - begin;
                        if (begin >= 0 && count > 0 && size_t(count) <= kMaxWormholesPerSystem) {
                            for (int wi = begin; wi < end && uint32_t(pendingLinks.size()) < kMaxLanes * 2u; ++wi) {
                                const char* wh = readField<const char*>(whListData, 16 + size_t(wi) * sizeof(void*));
                                if (!wh)
                                    continue;
                                const uint8_t ep = readField<uint8_t>(wh, 0);
                                double vec[3] = {};
                                std::memcpy(vec, wh + 8, sizeof(vec));
                                if (!std::isfinite(vec[0]) || !std::isfinite(vec[1]) || !std::isfinite(vec[2]))
                                    continue;
                                PendingWormhole pw{};
                                pw.fromId = sysId;
                                pw.galaxy = galaxy;
                                pw.explored = (ep & 0x80u) != 0;
                                pw.destPos[0] = ps.pos[0] + vec[0];
                                pw.destPos[1] = ps.pos[1] + vec[1];
                                pw.destPos[2] = ps.pos[2] + vec[2];
                                pendingLinks.append(pw);
                            }
                        }
                    }
                }
            }
            sysNode = readField<const char*>(sysNode, 0);
        }
        sectorNode = readField<const char*>(sectorNode, 0);
    }

    if (parsedStars.isEmpty())
        return false;

    std::sort(parsedStars.begin(), parsedStars.end(), [](const ParsedStar& a, const ParsedStar& b) {
        return a.star.id < b.star.id;
    });

    QVector<OsmMapStar> nextStars;
    nextStars.reserve(parsedStars.size());
    for (const ParsedStar& ps : qAsConst(parsedStars))
        nextStars.append(ps.star);

    // By x, so that a wormhole looks only at the few stars near its end: this runs while the game draws.
    QVector<int> byX(parsedStars.size());
    for (int i = 0; i < byX.size(); ++i)
        byX[i] = i;
    std::sort(byX.begin(), byX.end(), [&](int a, int b) { return parsedStars[a].pos[0] < parsedStars[b].pos[0]; });

    // Resolve wormhole destination vectors to matching stars in the same galaxy (<= 0.1 pc per axis).
    QVector<OsmMapLane> nextLanes;
    QSet<uint64_t> seenEdges;
    for (const PendingWormhole& pw : qAsConst(pendingLinks)) {
        if (uint32_t(nextLanes.size()) >= kMaxLanes)
            break;
        double bestDist = 0.03; // 3 * (0.1)^2
        uint32_t bestId = 0;
        auto near = std::lower_bound(byX.cbegin(), byX.cend(), pw.destPos[0] - 0.1, [&](int i, double x) { return parsedStars[i].pos[0] < x; });
        for (; near != byX.cend() && parsedStars[*near].pos[0] <= pw.destPos[0] + 0.1; ++near) {
            const ParsedStar& cand = parsedStars.at(*near);
            if (cand.galaxy != pw.galaxy || cand.star.id == pw.fromId)
                continue;
            const double dx = std::fabs(cand.pos[0] - pw.destPos[0]);
            if (dx > 0.1)
                continue;
            const double dy = std::fabs(cand.pos[1] - pw.destPos[1]);
            if (dy > 0.1)
                continue;
            const double dz = std::fabs(cand.pos[2] - pw.destPos[2]);
            if (dz > 0.1)
                continue;
            const double d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= bestDist) {
                bestDist = d2;
                bestId = cand.star.id;
            }
        }
        if (bestId == 0)
            continue;
        const uint32_t lo = std::min(pw.fromId, bestId);
        const uint32_t hi = std::max(pw.fromId, bestId);
        const uint64_t edgeKey = (uint64_t(lo) << 32) | uint64_t(hi);
        if (seenEdges.contains(edgeKey))
            continue;
        seenEdges.insert(edgeKey);
        OsmMapLane lane{};
        lane.from = lo;
        lane.to = hi;
        lane.explored = pw.explored ? 1u : 0u;
        nextLanes.append(lane);
    }

    std::sort(nextLanes.begin(), nextLanes.end(), [](const OsmMapLane& a, const OsmMapLane& b) {
        if (a.from != b.from)
            return a.from < b.from;
        return a.to < b.to;
    });

    uint64_t digest = 14695981039346656037ull;
    for (const OsmMapStar& s : qAsConst(nextStars))
        digest = fnv1aMix(digest, &s, sizeof(s));
    for (const OsmMapLane& l : qAsConst(nextLanes))
        digest = fnv1aMix(digest, &l, sizeof(l));

    QMutexLocker locked(&m_lock);
    if (digest == m_lastDigest && m_version > 0)
        return false;
    m_lastDigest = digest;
    m_stars = std::move(nextStars);
    m_lanes = std::move(nextLanes);
    ++m_version;
    if (m_version == 0)
        m_version = 1;
    return true;
}

void StarMap::setClientForTest(void** global, const void* (*parentSector)(const void*), void (*relativeTo)(const void*, double[3], const void*), int atomId, bool knowsWaypoints)
{
    m_bound = m_isVerifiedClient = true;
    m_gpAuGlobal = global;
    m_parentSector = parentSector;
    m_relativeTo = relativeTo;
    m_atomId = atomId;
    m_knowsWaypoints = knowsWaypoints;
}

void StarMap::setGalaxyPicturesForTest(const QString& folder, double (*radius)(int), double (*core)(int))
{
    m_galaxyPictures = folder;
    m_galaxyRadius = radius;
    m_galaxyCore = core;
}

void StarMap::loadGalaxy(int galaxy)
{
    if (galaxy < 0 || galaxy >= int(std::size(kGalaxies)) || galaxy == m_galaxyOf || m_isLoadingGalaxy || !m_galaxyRadius || !m_galaxyCore)
        return;
    if (m_galaxyLoader.joinable())
        m_galaxyLoader.join(); // it is done
    m_galaxyOf = galaxy;
    const double radius = m_galaxyRadius(galaxy), core = m_galaxyCore(galaxy);
    {
        QMutexLocker locked(&m_lock);
        m_hasGalaxy = false;
        m_galaxyRgba.clear();
    }
    if (!std::isfinite(radius) || !std::isfinite(core) || radius <= 0 || core < 0)
        return;
    const QString path = QStringLiteral("%1/%2.png").arg(m_galaxyPictures, QLatin1String(kGalaxies[galaxy]));
    m_isLoadingGalaxy = true;
    m_galaxyLoader = std::thread([this, path, radius, core] {
        QImage picture(path);
        if (std::max(picture.width(), picture.height()) > kGalaxyPictureDim)
            picture = picture.scaled(kGalaxyPictureDim, kGalaxyPictureDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        picture = picture.convertToFormat(QImage::Format_RGBA8888); // without gaps between its lines
        if (!picture.isNull()) {
            QMutexLocker locked(&m_lock);
            m_galaxyW = uint32_t(picture.width());
            m_galaxyH = uint32_t(picture.height());
            m_radiusPc = float(radius);
            m_corePc = float(core);
            m_galaxyRgba = QByteArray(reinterpret_cast<const char*>(picture.constBits()), int(picture.sizeInBytes()));
            m_hasGalaxy = true;
            if (m_version != 0 && ++m_version == 0) // so that mods look again
                m_version = 1;
        }
        m_isLoadingGalaxy = false;
    });
}

bool StarMap::refreshFromRawDataForTest(const void* starMapData)
{
    return applyRawStarMapData(starMapData);
}

void StarMap::refreshFromClient()
{
    void** gpGlobal = nullptr;
    double (*radiusFn)(int) = nullptr;
    double (*coreFn)(int) = nullptr;
    {
        QMutexLocker locked(&m_lock);
        if (!m_bound || !m_isVerifiedClient || !m_gpAuGlobal)
            return;
        gpGlobal = m_gpAuGlobal;
        radiusFn = m_galaxyRadius;
        coreFn = m_galaxyCore;
    }

    const char* const global = static_cast<const char*>(*gpGlobal);
    if (!global)
        return;

    auto* rwLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(global + kStarMapLockOffset));
    if (!rwLock->tryLockForRead())
        return;

    const void* const starMapData = global + kStarMapOffset;
    // Traverse under the read lock with bounded iteration, copying out plain values only.
    const bool updated = applyRawStarMapData(starMapData);
    Q_UNUSED(updated);
    rwLock->unlock();

    // Update galaxy radius/core hints only when no synthetic galaxy image was installed.
    if (radiusFn || coreFn) {
        const double r = radiusFn ? radiusFn(0) : 0.0;
        const double c = coreFn ? coreFn(0) : 0.0;
        QMutexLocker locked(&m_lock);
        if (!m_hasGalaxy) {
            if (r > 0.0)
                m_radiusPc = float(r);
            if (c > 0.0)
                m_corePc = float(c);
        }
    }
}

void StarMap::refreshShip(OsmShip handle, const void* ship, double now)
{
    if (!handle || !ship || !m_bound || !m_isVerifiedClient || !m_gpAuGlobal || !m_parentSector || !m_relativeTo || m_atomId <= 0)
        return;
    const char* const global = static_cast<const char*>(*m_gpAuGlobal);
    const void* const sector = m_parentSector(ship);
    HereEntry entry;
    bool isKnown = false;
    if (global && sector) {
        double inSector[3] = {};
        m_relativeTo(ship, inSector, sector);
        const uint32_t sectorId = readField<uint32_t>(static_cast<const char*>(sector), size_t(m_atomId));
        auto* const mapLock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(global + kStarMapLockOffset));
        if (!mapLock->tryLockForRead())
            return; // the client is writing it: what is known stays
        int galaxy = -1;
        const char* node = readField<const char*>(global + kStarMapOffset, kMapBeforeBeginNxt);
        for (size_t i = 0; node && i < kMaxSectorsWalk; ++i, node = readField<const char*>(node, 0)) {
            if (readField<uint32_t>(node, kSystemId) != sectorId) // a sector's id lies where a system's does
                continue;
            galaxy = readField<uint8_t>(node, kSectorGalaxy);
            isKnown = true;
            for (int k = 0; k < 3; ++k) {
                const double v = readField<double>(node, kSectorLoc + size_t(k) * sizeof(double)) + inSector[k];
                isKnown = isKnown && std::isfinite(v);
                entry.at[k] = float(v);
            }
            break;
        }
        if (isKnown && now >= m_nextRead) {
            QElapsedTimer took;
            took.start();
            applyRawStarMapData(global + kStarMapOffset, galaxy);
            m_nextRead = now + std::max(kReadEvery, double(took.nsecsElapsed()) * kShareOfTime);
        }
        mapLock->unlock();
        if (isKnown)
            loadGalaxy(galaxy);
    }

    // Where the ship is bound for, which the game sends to everyone aboard.
    QVector<uint32_t> route;
    bool isRouteRead = false;
    if (m_knowsWaypoints) {
        const char* const base = static_cast<const char*>(ship);
        auto* const lock = reinterpret_cast<QReadWriteLock*>(const_cast<char*>(base + kShipWaypointLock));
        if (lock->tryLockForRead()) {
            struct Waypoint
            {
                quint32 system, destination;
                double at[3];
            };
            static_assert(sizeof(Waypoint) == 0x20, "not laid out as the client's");
            const auto& all = *reinterpret_cast<const QVector<Waypoint>*>(base + kShipWaypoints);
            for (int i = 0; i < all.size() && uint32_t(route.size()) < kMaxRouteStars; ++i)
                if (all.at(i).system && (route.isEmpty() || route.last() != all.at(i).system))
                    route.append(all.at(i).system);
            isRouteRead = true;
            lock->unlock();
        }
    }

    QMutexLocker locked(&m_lock);
    if (!isRouteRead)
        route = m_routes.value(handle);
    entry.selectedStar = route.isEmpty() ? 0 : route.first();
    // The player is aboard one ship, or one within another: a few handles, and old ones are of no use.
    if (m_here.size() > 16) {
        m_here.clear();
        m_routes.clear();
    }
    if (isKnown)
        m_here.insert(handle, entry);
    else
        m_here.remove(handle);
    m_routes.insert(handle, route);
}

uint32_t StarMap::version() const
{
    QMutexLocker locked(&m_lock);
    return m_version;
}

uint32_t StarMap::stars(OsmMapStar* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locked(&m_lock);
    if (m_version == 0)
        return 0;
    const uint32_t total = std::min<uint32_t>(uint32_t(m_stars.size()), kMaxStars);
    if (out && stride > 0) {
        const uint32_t count = std::min(total, most);
        const size_t copyBytes = std::min<size_t>(stride, sizeof(OsmMapStar));
        char* dstBase = reinterpret_cast<char*>(out);
        for (uint32_t i = 0; i < count; ++i) {
            OsmMapStar star = m_stars[int(i)];
            if (m_hideUnnamed) {
                const QString scrubbed = ship::scrubUnnamedSystem(readCStringUtf8(star.name));
                writeCStringUtf8(star.name, scrubbed);
            }
            std::memcpy(dstBase + size_t(i) * stride, &star, copyBytes);
        }
    }
    return total;
}

uint32_t StarMap::lanes(OsmMapLane* out, uint32_t stride, uint32_t most) const
{
    QMutexLocker locked(&m_lock);
    if (m_version == 0)
        return 0;
    const uint32_t total = std::min<uint32_t>(uint32_t(m_lanes.size()), kMaxLanes);
    if (out && stride > 0) {
        const uint32_t count = std::min(total, most);
        const size_t copyBytes = std::min<size_t>(stride, sizeof(OsmMapLane));
        char* dstBase = reinterpret_cast<char*>(out);
        for (uint32_t i = 0; i < count; ++i)
            std::memcpy(dstBase + size_t(i) * stride, &m_lanes[int(i)], copyBytes);
    }
    return total;
}

uint32_t StarMap::route(OsmShip ship, uint32_t* starIds, uint32_t most) const
{
    QMutexLocker locked(&m_lock);
    if (m_version == 0)
        return 0;
    const auto it = m_routes.constFind(ship);
    if (it == m_routes.constEnd())
        return 0;
    const uint32_t total = std::min<uint32_t>(uint32_t(it->size()), kMaxRouteStars);
    if (starIds) {
        const uint32_t count = std::min(total, most);
        if (count > 0)
            std::memcpy(starIds, it->constData(), size_t(count) * sizeof(uint32_t));
    }
    return total;
}

bool StarMap::here(OsmShip ship, float at[3], uint32_t* selectedStar) const
{
    QMutexLocker locked(&m_lock);
    const auto it = m_here.constFind(ship);
    if (m_version == 0 || it == m_here.constEnd()) {
        if (at) {
            at[0] = 0.f;
            at[1] = 0.f;
            at[2] = 0.f;
        }
        if (selectedStar)
            *selectedStar = 0;
        return false;
    }
    if (at) {
        at[0] = it->at[0];
        at[1] = it->at[1];
        at[2] = it->at[2];
    }
    if (selectedStar)
        *selectedStar = it->selectedStar;
    return true;
}

bool StarMap::galaxy(uint32_t* w, uint32_t* h, float* radiusPc, float* corePc, uint8_t* rgba, uint32_t maxBytes) const
{
    QMutexLocker locked(&m_lock);
    if (m_version == 0 || !m_hasGalaxy || m_galaxyW == 0 || m_galaxyH == 0)
        return false;
    if (m_galaxyW > kMaxGalaxyDim || m_galaxyH > kMaxGalaxyDim)
        return false;
    const uint64_t need = uint64_t(m_galaxyW) * uint64_t(m_galaxyH) * 4ull;
    if (need > kMaxGalaxyBytes || uint64_t(m_galaxyRgba.size()) < need)
        return false;
    if (w)
        *w = m_galaxyW;
    if (h)
        *h = m_galaxyH;
    if (radiusPc)
        *radiusPc = m_radiusPc;
    if (corePc)
        *corePc = m_corePc;
    if (!rgba)
        return true;
    if (uint64_t(maxBytes) < need)
        return false;
    std::memcpy(rgba, m_galaxyRgba.constData(), size_t(need));
    return true;
}

} // namespace game
