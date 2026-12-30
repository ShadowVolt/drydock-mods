// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the kinds of parts, and which system each belongs to.
#include "design.h"

#include "../mods/display_packs.h"
#include "calls.h"
#include "modlimits.h"

#include <QDataStream>
#include <QImage>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ship {

namespace {

// AuScPart::PART_TYPE (data/designs/auscparts.h:1327-1420), those that are told apart here.
enum PartType {
    PanelFtlDrive = 13, PanelLifeSupport, PanelManeuverDrive, PanelPowerPlant, PanelSensor, PanelShield, PanelWeapon,
    StationCommand, StationEngineer, StationFireControl, StationHelm, StationMedic, StationNavigator, StationPowerRelay, StationSensor, StationShield, StationTransporter,
    ConsoleCommand, ConsoleEngineer, ConsoleFireControl, ConsoleHelm, ConsoleMedic, ConsoleNavigator, ConsolePowerRelay, ConsoleSensor, ConsoleShield, ConsoleTransporter,
    SpaceVehicleParkingSpot = 44, SpaceVehicleLauncher = 45, Turret = 57, SpaceVehicleLandingSystem = 62,
    PartRoom = 5, PartRoomVoid = 72, PanelCapacitor = 75, RocketParkingSpot = 78
};
static_assert(StationCommand == 20 && ConsoleCommand == 30 && ConsoleTransporter == 39, "as the game counts them");
static_assert(PartRoom == 5 && PartRoomVoid == 72, "as the game counts room parts");

QMutex& hiddenPrefixLock()
{
    static QMutex lock;
    return lock;
}

QSet<QString>& hiddenPrefixStore()
{
    static QSet<QString> store;
    return store;
}

bool groupHasTokenPrefix(const QString& group, const QSet<QString>& prefixes)
{
    if (prefixes.isEmpty() || group.isEmpty())
        return false;
    const QStringList tokens = group.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString& tok : tokens) {
        if (!tok.startsWith(QLatin1Char('#')))
            continue;
        for (const QString& p : prefixes) {
            if (!p.isEmpty() && tok.startsWith(p, Qt::CaseInsensitive))
                return true;
        }
    }
    return false;
}

constexpr qint64 kLookAgainMs = 2000, kLookSoonMs = 250; // for a design that is there, and for one that hasn't come
constexpr int kMostKept = 500;
constexpr int kMostRefused = 200; // of one ship: nobody reads more of them
constexpr double kFar = 1e6;      // feet: no part of a ship is there

bool middleOf(const DesignCalls& game, const void* part, float out[3])
{
    Point low, high;
    if (game.extents < 0 || !entryOf<bool (*)(const void*, Point*, Point*)>(part, game.extents)(part, &low, &high))
        return false;
    const double middle[3] = {(low.x + high.x) / 2, (low.y + high.y) / 2, (low.z + high.z) / 2};
    for (int i = 0; i < 3; ++i) {
        if (!(std::fabs(middle[i]) < kFar))
            return false;
        out[i] = float(middle[i]);
    }
    return true;
}

} // namespace

uint32_t systemOfType(int type)
{
    if (type >= StationCommand && type <= ConsoleTransporter)
        return OSM_SYSTEM_CONSOLE;
    switch (type) {
    case PanelFtlDrive:
        return OSM_SYSTEM_FTL;
    case PanelLifeSupport:
        return OSM_SYSTEM_LIFE_SUPPORT;
    case PanelManeuverDrive:
        return OSM_SYSTEM_DRIVE;
    case PanelPowerPlant:
        return OSM_SYSTEM_POWER_PLANT;
    case PanelSensor:
        return OSM_SYSTEM_SENSORS;
    case PanelShield:
        return OSM_SYSTEM_SHIELDS;
    case PanelWeapon:
        return OSM_SYSTEM_WEAPON;
    case PanelCapacitor:
        return OSM_SYSTEM_CAPACITOR;
    case Turret:
        return OSM_SYSTEM_TURRET;
    case SpaceVehicleLauncher:
        return OSM_SYSTEM_VEHICLE_LAUNCH;
    case SpaceVehicleParkingSpot:
    case RocketParkingSpot:
    case SpaceVehicleLandingSystem:
        return OSM_SYSTEM_VEHICLE_LANDING;
    default:
        return 0;
    }
}

uint32_t stationOfType(int type)
{
    switch (type) {
    case StationCommand:
    case ConsoleCommand:
        return OSM_STATION_COMMAND;
    case StationEngineer:
    case ConsoleEngineer:
        return OSM_STATION_ENGINEER;
    case StationFireControl:
    case ConsoleFireControl:
        return OSM_STATION_FIRE_CONTROL;
    case StationHelm:
    case ConsoleHelm:
        return OSM_STATION_HELM;
    case StationMedic:
    case ConsoleMedic:
        return OSM_STATION_SURGERY;
    case StationNavigator:
    case ConsoleNavigator:
        return OSM_STATION_NAVIGATION;
    case StationPowerRelay:
    case ConsolePowerRelay:
        return OSM_STATION_POWER_RELAY;
    case StationSensor:
    case ConsoleSensor:
        return OSM_STATION_SENSORS;
    case StationShield:
    case ConsoleShield:
        return OSM_STATION_SHIELDS;
    case StationTransporter:
    case ConsoleTransporter:
        return OSM_STATION_TRANSPORTER;
    case Turret:
        return OSM_STATION_TURRET;
    default:
        return 0;
    }
}

bool isRoomPartType(int type)
{
    return type == PartRoom || type == PartRoomVoid;
}

bool isWalkSpotPartType(int partType)
{
    if (partType >= StationCommand && partType <= ConsoleTransporter)
        return true;
    switch (partType) {
    case 42: // Part_TroopPost
    case 43: // Part_GroundParkingSpot
    case 44: // Part_SpaceVehicleParkingSpot
    case 45: // Part_SpaceVehicleLauncher
    case 46: // Part_Berth*
    case 47:
    case 48:
    case 49:
    case 50:
    case 51: // Part_GameTable
    case 62: // Part_SpaceVehicleLandingSystem
    case 76: // Part_WaterParkingSpot
    case 78: // Part_RocketParkingSpot
    case 83: // Part_CitizenPost
    case 84: // Part_LivestockPost
    case 85: // Part_SpacecraftParkingSpot
    case 86: // Part_StationDesigner
    case 92: // Part_ItemSpot
    case 93: // Part_VehicleSpot
        return true;
    default:
        return false;
    }
}

namespace {

bool readAuPoint3f(QDataStream& in, std::array<float, 3>* out)
{
    double x = 0.0, y = 0.0, z = 0.0;
    in >> x >> y >> z;
    if (in.status() != QDataStream::Ok)
        return false;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return false;
    if (std::fabs(x) > 1e7 || std::fabs(y) > 1e7 || std::fabs(z) > 1e7)
        return false;
    if (out)
        *out = {float(x), float(y), float(z)};
    return true;
}

bool skipAuFaceList(QDataStream& in, int maxBytes)
{
    quint32 faces = 0;
    in >> faces;
    if (in.status() != QDataStream::Ok || faces > limits::kTriangles)
        return false;
    uint64_t triangles = 0;
    for (quint32 f = 0; f < faces; ++f) {
        quint8 faceType = 0, has = 0;
        in >> faceType >> has;
        if (in.status() != QDataStream::Ok || faceType < 1 || faceType > 3)
            return false;
        const int attrBytes = (has & 0x01 ? 1 : 0) + (has & 0x02 ? 1 : 0) + (has & 0x04 ? 4 : 0) +
                              (has & 0x08 ? 11 : 0) + (has & 0x10 ? 4 : 0) + (has & 0x20 ? 4 : 0) +
                              (has & 0x40 ? 4 : 0) + (has & 0x80 ? 1 : 0);
        if (attrBytes && in.skipRawData(attrBytes) != attrBytes)
            return false;
        quint32 count = faceType;
        if (faceType == 3) {
            quint32 edges = 0;
            in >> edges;
            if (in.status() != QDataStream::Ok)
                return false;
            const uint64_t edgeBytes = uint64_t(edges) * 48ull;
            if (edgeBytes > uint64_t(maxBytes) || edgeBytes > uint64_t(std::numeric_limits<int>::max()))
                return false;
            if (edgeBytes && in.skipRawData(int(edgeBytes)) != int(edgeBytes))
                return false;
            in >> count;
            if (in.status() != QDataStream::Ok)
                return false;
        }
        if (count > limits::kTriangles - triangles)
            return false;
        triangles += count;
        for (quint32 t = 0; t < count; ++t) {
            for (int c = 0; c < 3; ++c) {
                // AuPointTexN (3*8 + 2*4 + 3*8 = 56 bytes) + AuScPoint `has` (1 byte).
                if (in.skipRawData(56) != 56)
                    return false;
                quint8 chas = 0;
                in >> chas;
                if (in.status() != QDataStream::Ok)
                    return false;
                const int more = (chas & 0x02 ? 8 : 0) + (chas & 0x04 ? 4 : 0) + (chas & 0x10 ? 11 : 0);
                if (more && in.skipRawData(more) != more)
                    return false;
            }
        }
    }
    return in.status() == QDataStream::Ok;
}

bool readAuStatePartHeader(QDataStream& in, int maxBytes, uint8_t* stateOut)
{
    quint8 state = 0, stateCount = 0;
    in >> state >> stateCount;
    if (in.status() != QDataStream::Ok || stateCount > 64)
        return false;
    if (stateOut)
        *stateOut = state;
    for (quint8 i = 0; i < stateCount; ++i) {
        quint8 s = 0;
        in >> s;
        if (in.status() != QDataStream::Ok || !skipAuFaceList(in, maxBytes))
            return false;
    }
    return in.status() == QDataStream::Ok;
}

bool readAuPathSeg(QDataStream& in, uint8_t version, ParsedPathSeg* out)
{
    ParsedPathSeg seg;
    if (version >= 0x09) {
        quint8 hasWhat = 0;
        in >> hasWhat;
        if (in.status() != QDataStream::Ok)
            return false;
        seg.isLadder = (hasWhat & 0x10) != 0;
        if (hasWhat & 0x01)
            in >> seg.cost;
        if (hasWhat & 0x02)
            in >> seg.liftId;
        if (!readAuPoint3f(in, &seg.p0) || !readAuPoint3f(in, &seg.p1))
            return false;
        if (hasWhat & 0x04)
            in >> seg.stop1;
        if (hasWhat & 0x08)
            in >> seg.stop2;
    } else {
        if (!readAuPoint3f(in, &seg.p0) || !readAuPoint3f(in, &seg.p1))
            return false;
    }
    if (in.status() != QDataStream::Ok)
        return false;
    if (out)
        *out = std::move(seg);
    return true;
}

bool readAuMatrix4x4(QDataStream& in, double m[16])
{
    std::memset(m, 0, 16 * sizeof(double));
    m[0] = 1.0;
    m[5] = 1.0;
    m[10] = 1.0;
    m[15] = 1.0;
    quint8 hasWhat = 0;
    in >> hasWhat;
    if (in.status() != QDataStream::Ok)
        return false;
    if (!hasWhat)
        return true;
    in >> m[0] >> m[1] >> m[2];
    if (hasWhat & 0x01) in >> m[3]; else m[3] = 0.0;
    in >> m[4] >> m[5] >> m[6];
    if (hasWhat & 0x02) in >> m[7]; else m[7] = 0.0;
    in >> m[8] >> m[9] >> m[10];
    if (hasWhat & 0x04) in >> m[11]; else m[11] = 0.0;
    if (hasWhat & 0x08) in >> m[12]; else m[12] = 0.0;
    if (hasWhat & 0x10) in >> m[13]; else m[13] = 0.0;
    if (hasWhat & 0x20) in >> m[14]; else m[14] = 0.0;
    if (hasWhat & 0x40) in >> m[15]; else m[15] = 1.0;
    if (in.status() != QDataStream::Ok)
        return false;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i]))
            return false;
    }
    return true;
}

} // namespace

bool parsePackedWalkPart(const QByteArray& packed, ParsedWalkPart* out)
{
    if (!out || packed.size() < 2)
        return false;
    *out = ParsedWalkPart{};

    QDataStream in(packed);
    in.setVersion(QDataStream::Qt_4_1);
    quint8 type = 0, bits = 0, version = 0;
    in >> type >> bits;
    if (in.status() != QDataStream::Ok)
        return false;
    if ((bits >> 4) == 0x0f) {
        in >> version;
        if (in.status() != QDataStream::Ok)
            return false;
    } else if ((bits >> 4) == 0x07) {
        version = 5;
    } else {
        version = bits >> 4;
    }
    out->type = type;
    out->version = version;
    out->isHidden = (bits & 0x01) != 0;
    out->isOmitted = (bits & 0x04) != 0;

    if (version >= 0x12) {
        qint64 steamId = 0;
        QString archName;
        in >> steamId >> archName;
    } else if (version >= 0x03) {
        quint32 archId = 0;
        QString archName;
        in >> archId >> archName;
    }
    if (version >= 0x10)
        in >> out->group;
    if (in.status() != QDataStream::Ok)
        return false;

    const int maxBytes = packed.size();
    switch (type) {
    case 72: { // Part_RoomVoid
        if (!skipAuFaceList(in, maxBytes))
            return false;
        quint8 voidHas = 0;
        in >> voidHas;
        if (in.status() != QDataStream::Ok)
            return false;
        if (voidHas & 0x80)
            in >> out->voidPartId;
        quint8 roomHas = 0;
        in >> roomHas;
        if (in.status() != QDataStream::Ok)
            return false;
        out->gravityType = roomHas & 0x0f;
        if (roomHas & 0x10) {
            if (!readAuPoint3f(in, &out->gravityUp))
                return false;
            if (std::fabs(out->gravityUp[0]) < 1e-6f &&
                std::fabs(out->gravityUp[1]) < 1e-6f &&
                std::fabs(out->gravityUp[2]) < 1e-6f) {
                out->gravityUp = {0.f, 0.f, 1.f};
            }
        }
        if (version < 0x10 && (roomHas & 0x20)) {
            QString oldName;
            in >> oldName;
            if (out->group.isEmpty())
                out->group = oldName;
        }
        if (roomHas & 0x40)
            in >> out->access;
        return in.status() == QDataStream::Ok;
    }
    case 73:   // Part_PathWalk
    case 74: { // Part_PathLadder
        if (!readAuPathSeg(in, version, &out->pathSeg))
            return false;
        if (version >= 0x04) {
            quint8 pathHas = 0;
            in >> pathHas;
            if (in.status() != QDataStream::Ok)
                return false;
            if (pathHas & 0x80)
                in >> out->pathPartId;
        }
        if (type == 74) {
            if (!readAuPoint3f(in, &out->facing))
                return false;
            out->pathSeg.isLadder = true;
        }
        return in.status() == QDataStream::Ok;
    }
    case 6: { // Part_Door
        if (!readAuStatePartHeader(in, maxBytes, &out->doorState))
            return false;
        if (version >= 0x0e) {
            float margin = 0.f, xyMax = 0.f, xyMin = 0.f, xzMax = 0.f, xzMin = 0.f, yzMax = 0.f, yzMin = 0.f;
            QImage xyImg, xzImg, yzImg;
            in >> margin >> xyMax >> xyMin >> xyImg >> xzMax >> xzMin >> xzImg >> yzMax >> yzMin >> yzImg;
            if (in.status() != QDataStream::Ok)
                return false;
            quint8 hasWhat = 0;
            in >> hasWhat;
            if (in.status() != QDataStream::Ok)
                return false;
            if (hasWhat & 0x01)
                in >> out->doorBits;
            if (hasWhat & 0x02)
                in >> out->doorStopName;
            if (hasWhat & 0x04) {
                if (!readAuPoint3f(in, &out->opLoc1))
                    return false;
            }
            if (hasWhat & 0x08) {
                if (!readAuPoint3f(in, &out->opLoc2))
                    return false;
            }
            if (hasWhat & 0x10)
                in >> out->access;
            if (version >= 0x12 && (hasWhat & 0x20)) {
                quint16 partId = 0;
                in >> partId;
            }
        }
        return in.status() == QDataStream::Ok;
    }
    case 9: { // Part_Lift
        if (!readAuStatePartHeader(in, maxBytes, &out->doorState))
            return false;
        in >> out->liftStop;
        if (in.status() != QDataStream::Ok)
            return false;
        // PART_SERIALIZE_VER 0x11 (2.0.9.6) writes NO settings byte after m_Stop (added only in >= 0x13).
        if (version >= 0x13) {
            quint8 settings = 0;
            in >> settings;
            if (in.status() != QDataStream::Ok)
                return false;
        }
        quint8 hasWhat = 0;
        in >> hasWhat;
        if (in.status() != QDataStream::Ok)
            return false;
        const quint8 stopCount = hasWhat & 0x1f;
        out->liftStops.reserve(stopCount);
        for (quint8 i = 0; i < stopCount; ++i) {
            ParsedLiftStop st;
            in >> st.name;
            if (in.status() != QDataStream::Ok || !readAuMatrix4x4(in, st.matrix))
                return false;
            out->liftStops.append(std::move(st));
        }
        if (hasWhat & 0x80)
            in >> out->gravityType;
        else
            out->gravityType = (version < 0x0f) ? 1u : 0u;
        if (hasWhat & 0x40) {
            if (!readAuPoint3f(in, &out->gravityUp))
                return false;
            if (std::fabs(out->gravityUp[0]) < 1e-6f &&
                std::fabs(out->gravityUp[1]) < 1e-6f &&
                std::fabs(out->gravityUp[2]) < 1e-6f) {
                out->gravityUp = {0.f, 0.f, 1.f};
            }
        }
        if (hasWhat & 0x20) {
            quint16 pathCount = 0;
            in >> pathCount;
            if (in.status() != QDataStream::Ok || pathCount > 512)
                return false;
            out->liftPaths.reserve(pathCount);
            for (quint16 i = 0; i < pathCount; ++i) {
                ParsedPathSeg seg;
                if (!readAuPathSeg(in, version, &seg))
                    return false;
                out->liftPaths.append(std::move(seg));
            }
        }
        return in.status() == QDataStream::Ok;
    }
    default:
        return true; // Header parsed cleanly (used for BIT_HIDE / BIT_Omit checks).
    }
}

uint32_t smallestContainingRoomId(const QVector<OsmWalkRoom>& rooms, const float pos[3])
{
    if (!pos)
        return 0u;
    uint32_t bestId = 0u;
    double bestVol = std::numeric_limits<double>::max();
    for (const OsmWalkRoom& r : rooms) {
        if (pos[0] >= r.bbox_min[0] - 0.1f && pos[0] <= r.bbox_max[0] + 0.1f &&
            pos[1] >= r.bbox_min[1] - 0.1f && pos[1] <= r.bbox_max[1] + 0.1f &&
            pos[2] >= r.bbox_min[2] - 0.5f && pos[2] <= r.bbox_max[2] + 0.5f) {
            const double dx = std::max(0.0, double(r.bbox_max[0] - r.bbox_min[0]));
            const double dy = std::max(0.0, double(r.bbox_max[1] - r.bbox_min[1]));
            const double dz = std::max(0.0, double(r.bbox_max[2] - r.bbox_min[2]));
            const double vol = dx * dy * dz;
            if (bestId == 0u || vol < bestVol) {
                bestId = r.room_id;
                bestVol = vol;
            }
        }
    }
    return bestId;
}

void appendWalkEdgesForPart(uint16_t partId, const ParsedWalkPart& parsed, bool hasExtents,
                            const float bboxMin[3], const float bboxMax[3],
                            uint32_t* nextEdgeId, QVector<OsmWalkEdge>* edgesOut)
{
    if (!edgesOut || !nextEdgeId || parsed.isOmitted)
        return;
    constexpr uint32_t kMaxEdges = 512;
    if (uint32_t(edgesOut->size()) >= kMaxEdges)
        return;

    const auto makeBase = [&](uint32_t kind) -> OsmWalkEdge {
        OsmWalkEdge e = {};
        e.edge_id = (*nextEdgeId)++;
        e.edge_kind = kind;
        e.part_id = partId;
        e.open = 1u;
        e.gravity_up[2] = 1.f;
        return e;
    };

    if (parsed.type == 73 || parsed.type == 74) {
        const uint32_t kind = parsed.type == 74
            ? uint32_t(OSM_EDGE_LADDER)
            : (std::fabs(parsed.pathSeg.p1[2] - parsed.pathSeg.p0[2]) > 0.5f
                ? uint32_t(OSM_EDGE_STAIR)
                : uint32_t(OSM_EDGE_WALK));
        OsmWalkEdge e = makeBase(kind);
        std::copy(parsed.pathSeg.p0.begin(), parsed.pathSeg.p0.end(), e.p0);
        std::copy(parsed.pathSeg.p1.begin(), parsed.pathSeg.p1.end(), e.p1);
        e.lift_id = parsed.pathSeg.liftId;
        if (!parsed.pathSeg.stop1.isEmpty())
            putText(e.stop_name, parsed.pathSeg.stop1);
        edgesOut->append(e);
    } else if (parsed.type == 6) {
        OsmWalkEdge e = makeBase(uint32_t(OSM_EDGE_DOOR));
        const bool hasOp1 = std::fabs(parsed.opLoc1[0]) + std::fabs(parsed.opLoc1[1]) + std::fabs(parsed.opLoc1[2]) > 1e-4f;
        const bool hasOp2 = std::fabs(parsed.opLoc2[0]) + std::fabs(parsed.opLoc2[1]) + std::fabs(parsed.opLoc2[2]) > 1e-4f;
        if (hasOp1 && hasOp2) {
            std::copy(parsed.opLoc1.begin(), parsed.opLoc1.end(), e.p0);
            std::copy(parsed.opLoc2.begin(), parsed.opLoc2.end(), e.p1);
        } else if (hasExtents && bboxMin && bboxMax) {
            for (int i = 0; i < 3; ++i) {
                const float mid = (bboxMin[i] + bboxMax[i]) * 0.5f;
                e.p0[i] = mid;
                e.p1[i] = mid;
            }
        }
        e.access = parsed.access;
        e.open = (parsed.doorState != 0) ? 1u : 0u;
        e.locked = (parsed.doorBits & 0x01u) != 0 ? 1u : 0u;
        if (!parsed.doorStopName.isEmpty())
            putText(e.stop_name, parsed.doorStopName);
        edgesOut->append(e);
    } else if (parsed.type == 9) {
        if (!parsed.liftPaths.isEmpty()) {
            for (int i = 0; i < parsed.liftPaths.size() && uint32_t(edgesOut->size()) < kMaxEdges; ++i) {
                const ParsedPathSeg& seg = parsed.liftPaths[i];
                OsmWalkEdge e = makeBase(uint32_t(OSM_EDGE_LIFT));
                std::copy(seg.p0.begin(), seg.p0.end(), e.p0);
                std::copy(seg.p1.begin(), seg.p1.end(), e.p1);
                e.lift_id = seg.liftId ? seg.liftId : partId;
                e.stop_index = uint32_t(i);
                putText(e.stop_name, seg.stop1.isEmpty() ? parsed.liftStop : seg.stop1);
                std::copy(parsed.gravityUp.begin(), parsed.gravityUp.end(), e.gravity_up);
                edgesOut->append(e);
            }
        } else {
            const double cx = (hasExtents && bboxMin && bboxMax) ? double(bboxMin[0] + bboxMax[0]) * 0.5 : 0.0;
            const double cy = (hasExtents && bboxMin && bboxMax) ? double(bboxMin[1] + bboxMax[1]) * 0.5 : 0.0;
            const double cz = (hasExtents && bboxMin && bboxMax) ? double(bboxMin[2] + bboxMax[2]) * 0.5 : 0.0;
            const auto xformPoint = [&](const double m[16], float out[3]) {
                out[0] = float(m[0] * cx + m[4] * cy + m[8] * cz + m[12]);
                out[1] = float(m[1] * cx + m[5] * cy + m[9] * cz + m[13]);
                out[2] = float(m[2] * cx + m[6] * cy + m[10] * cz + m[14]);
            };
            const auto rotateUp = [&](const double m[16], const std::array<float, 3>& up, float out[3]) {
                const double ux = m[0] * up[0] + m[4] * up[1] + m[8] * up[2];
                const double uy = m[1] * up[0] + m[5] * up[1] + m[9] * up[2];
                const double uz = m[2] * up[0] + m[6] * up[1] + m[10] * up[2];
                const double len = std::sqrt(ux * ux + uy * uy + uz * uz);
                if (std::isfinite(len) && len > 1e-6) {
                    out[0] = float(ux / len);
                    out[1] = float(uy / len);
                    out[2] = float(uz / len);
                } else {
                    out[0] = 0.f;
                    out[1] = 0.f;
                    out[2] = 1.f;
                }
            };
            for (int i = 1; i < parsed.liftStops.size() && uint32_t(edgesOut->size()) < kMaxEdges; ++i) {
                const ParsedLiftStop& a = parsed.liftStops[i - 1];
                const ParsedLiftStop& b = parsed.liftStops[i];
                OsmWalkEdge e = makeBase(uint32_t(OSM_EDGE_LIFT));
                xformPoint(a.matrix, e.p0);
                xformPoint(b.matrix, e.p1);
                e.lift_id = partId;
                e.stop_index = uint32_t(i - 1);
                putText(e.stop_name, a.name);
                rotateUp(b.matrix, parsed.gravityUp, e.gravity_up);
                edgesOut->append(e);
            }
        }
    }
}

bool isRuntimeHiddenPart(int partType, const QString& group, bool isBitHide, const QSet<QString>& prefixes)
{
    if (groupHasTokenPrefix(group, prefixes))
        return true;
    if (partType == 1 && isBitHide) {
        const QString markerKey = systemMarkerKey(group);
        if (!markerKey.isEmpty() && systemKindForMarkerKey(markerKey) != 0)
            return true;
    }
    return false;
}

void setRuntimeHiddenPrefixes(const QSet<QString>& prefixes)
{
    QMutexLocker locker(&hiddenPrefixLock());
    hiddenPrefixStore() = prefixes;
}

QSet<QString> runtimeHiddenPrefixes()
{
    QMutexLocker locker(&hiddenPrefixLock());
    return hiddenPrefixStore();
}

const SystemPart* placeOf(const QVector<SystemPart>& parts, uint32_t kind, uint32_t part)
{
    // BIT_HIDE Mesh parts tagged #osm1-x-sys-<key> are stored with type = -int(kind); lowest part ID wins over auto-inferred coords.
    const SystemPart* marker = nullptr;
    for (const SystemPart& p : parts) {
        if (p.type == -int(kind) && (!marker || p.part < marker->part))
            marker = &p;
    }
    if (marker)
        return marker;

    const bool atPanels = kind == OSM_SYSTEM_FTL || kind == OSM_SYSTEM_WEAPON;
    const SystemPart* lowest = nullptr;
    for (const SystemPart& p : parts) {
        const bool isKind = systemOfType(p.type) == kind;
        if (part && (atPanels ? isKind && p.of == part : p.part == part))
            return &p;
        if (isKind && (!lowest || p.part < lowest->part))
            lowest = &p;
    }
    return lowest;
}

DesignCalls::DesignCalls(const Binding& game)
{
    take(game, lock, game::kLockDesign);
    take(game, unlock, game::kUnlockDesign);
    take(game, id, game::kDesignId);
    take(game, parts, game::kDesignParts);
    take(game, pack, game::kPartPack);
    group = game.at().partGroup;
    type = game.slotOf(names::kMeshTable, names::kMeshType);
    extents = game.slotOf(names::kMeshTable, names::kMeshExtents);
    system = game.slotOf(names::kMeshTable, names::kMeshSystem);
}

HeldDesign::HeldDesign(const DesignCalls& calls, const DaSc* ship) : m_calls(calls), m_ship(ship)
{
    const void* const design = calls.lock(ship);
    if (design)
        m_parts = static_cast<const QHash<quint16, const void*>*>(calls.parts(design));
    if (m_parts && (m_parts->size() < 0 || m_parts->size() > 0x10000))
        m_parts = nullptr;
}

HeldDesign::~HeldDesign()
{
    m_calls.unlock(m_ship);
}

// One walk over the parts, then the tagged ones alone are packed. The design is held all the while.
Design readDesign(const DesignCalls& game, const DaSc* ship, const Kinds& kinds)
{
    Design d;
    d.id = game.id(ship);
    const HeldDesign held(game, ship);
    if (!held.parts())
        return d;
    d.parts = held.parts()->size();

    const QSet<QString> hiddenPrefixes = runtimeHiddenPrefixes();
    struct Tagged
    {
        quint16 id;
        const void* part;
        QString group;
    };
    QVector<Tagged> tagged;
    for (auto it = held.parts()->cbegin(); it != held.parts()->cend(); ++it) {
        const void* const part = it.value();
        if (!part)
            continue;
        const QString& group = *reinterpret_cast<const QString*>(static_cast<const char*>(part) + game.group);
        const bool isDisplayTagged = mayHaveDisplayTag(group);
        if (isDisplayTagged)
            tagged.append({it.key(), part, group});
        const bool isAnyModTagged = mayHaveTag(group) || group.contains(QLatin1String("#osm"), Qt::CaseInsensitive) ||
                                    group.contains(QLatin1String("#osd"), Qt::CaseInsensitive);
        const int type = game.type >= 0 ? (entryOf<int (*)(const void*)>(part, game.type)(part) & 0xff) : 0;
        if (isAnyModTagged) {
            OsmTaggedPart tp = {};
            tp.part = it.key();
            tp.part_type = uint32_t(type);
            Point low = {}, high = {};
            if (game.extents >= 0 && entryOf<bool (*)(const void*, Point*, Point*)>(part, game.extents)(part, &low, &high)) {
                tp.min[0] = float(low.x);
                tp.min[1] = float(low.y);
                tp.min[2] = float(low.z);
                tp.max[0] = float(high.x);
                tp.max[1] = float(high.y);
                tp.max[2] = float(high.z);
            }
            tp.is_room = isRoomPartType(type) ? 1u : 0u;
            putText(tp.group, group);
            d.taggedParts.append(tp);

            bool isBitHide = false;
            const QString markerKey = (type == 1) ? systemMarkerKey(group) : QString();
            const uint32_t markerKind = markerKey.isEmpty() ? 0u : systemKindForMarkerKey(markerKey);
            // System marker override: BIT_HIDE (0x01) Part_Mesh (type == 1) tagged #osm1-x-sys-<key>.
            if (markerKind != 0 && game.pack) {
                const QByteArray packed = game.pack(part);
                isBitHide = packed.size() >= 2 && quint8(packed.at(0)) == 1 && (quint8(packed.at(1)) & 0x01) != 0;
                float mid[3] = {};
                if (isBitHide && middleOf(game, part, mid)) {
                    SystemPart mp;
                    mp.part = it.key();
                    mp.type = -int(markerKind);
                    std::copy(mid, mid + 3, mp.middle);
                    d.systems.append(mp);
                }
            }
            if (isRuntimeHiddenPart(type, group, isBitHide, hiddenPrefixes))
                d.runtimeHiddenParts.insert(uint32_t(it.key()));

            if ((type == 1 || type == 4) && group.contains(QLatin1String("#osm1-anim"), Qt::CaseInsensitive)) {
                const QByteArray packed = game.pack(part);
                PartGeometry pg;
                pg.part = it.key();
                PackedPart pp;
                const bool ok = readPacked(packed, &pp, [&pg](const PackedCorner c[3], float opacity) {
                    if (!(opacity > 0.f))
                        return;
                    // Game winding is CW seen from outside; swap corners 1 and 2 for CCW outward OpenGL triangles.
                    const uint32_t base = uint32_t(pg.positions.size() / 3);
                    const int order[3] = {0, 2, 1};
                    for (int k = 0; k < 3; ++k) {
                        const PackedCorner& v = c[order[k]];
                        pg.positions.append(float(v.at[0]));
                        pg.positions.append(float(v.at[1]));
                        pg.positions.append(float(v.at[2]));
                        float nx = v.normal[0], ny = v.normal[1], nz = v.normal[2];
                        const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
                        if (nLen > 1e-6f && std::isfinite(nLen)) {
                            nx /= nLen;
                            ny /= nLen;
                            nz /= nLen;
                        } else {
                            nx = 0.f;
                            ny = 0.f;
                            nz = 1.f;
                        }
                        pg.normals.append(nx);
                        pg.normals.append(ny);
                        pg.normals.append(nz);
                        pg.uvs.append(v.uv[0]);
                        pg.uvs.append(v.uv[1]);
                        pg.indices.append(base + uint32_t(k));
                    }
                    pg.triTexIndices.append(c[0].texIndex);
                });
                if (ok && !pp.isOmitted && !pg.indices.isEmpty())
                    d.partGeoms.insert(it.key(), std::move(pg));
            }
        }
        if (!hiddenPrefixes.isEmpty() && isRuntimeHiddenPart(type, group, false, hiddenPrefixes))
            d.runtimeHiddenParts.insert(uint32_t(it.key()));
        if (game.type < 0)
            continue;
        const uint32_t system = systemOfType(type), station = stationOfType(type);
        if (!system && !station)
            continue;
        SystemPart p;
        p.part = it.key();
        p.type = type;
        if (!middleOf(game, part, p.middle))
            continue;
        if (station) {
            OsmStation s = {};
            s.part = p.part;
            s.kind = station;
            std::copy(p.middle, p.middle + 3, s.at);
            d.stations.append(s);
        }
        // SightedSystem gives an AuSysId: the system in the low half, the part in the two bytes behind it. For these two it is the station that the panel is tied to.
        if ((type == PanelWeapon || type == PanelFtlDrive) && game.system >= 0)
            p.of = uint16_t(entryOf<uint64_t (*)(const void*, quint16)>(part, game.system)(part, p.part) >> 32);
        if (system)
            d.systems.append(p);
    }
    std::sort(d.systems.begin(), d.systems.end(), [](const SystemPart& a, const SystemPart& b) { return a.part < b.part; });
    std::sort(d.stations.begin(), d.stations.end(), [](const OsmStation& a, const OsmStation& b) { return a.part < b.part; });
    std::sort(d.taggedParts.begin(), d.taggedParts.end(), [](const OsmTaggedPart& a, const OsmTaggedPart& b) { return a.part < b.part; });

    std::sort(tagged.begin(), tagged.end(), [](const Tagged& a, const Tagged& b) { return a.id < b.id; });
    for (const Tagged& t : qAsConst(tagged)) {
        QString why;
        const std::optional<Tag> tag = parseTag(t.group, kinds, &why);
        std::optional<Face> face;
        if (tag) {
            bool isLevel = tag->up;
            if (!isLevel) {
                if (!tag->pack.isEmpty()) {
                    const mods::DisplayDef* def = nullptr;
                    if (mods::resolveDisplayPackKind(tag->pack.toStdString(), tag->kind.toStdString(), def) && def)
                        isLevel = mods::isDisplayPackHologram(*def);
                    else
                        isLevel = kinds.value(tag->pack + QLatin1Char(':') + tag->kind, kinds.value(tag->kind, false));
                } else {
                    isLevel = kinds.value(tag->kind, false);
                }
            }
            face = faceOfPacked(t.id, game.pack(t.part), *tag, isLevel, &why);
        }
        if (face)
            d.faces.append(*face);
        else if (!why.isEmpty() && d.refused.size() < kMostRefused) // none for a part that is left out of the ship
            d.refused.append({t.id, t.group, why});
    }
    return d;
}

DesignBook::DesignBook(const Binding& game, const Kinds& kinds) : m_game(game), m_calls(game), m_kinds(kinds)
{
    m_clock.start();
}

const Design& DesignBook::of(const DaSc* ship, bool* fresh)
{
    *fresh = false;
    if (m_ships.size() > kMostKept)
        m_ships.clear();
    if (m_read.size() > kMostKept)
        m_read.clear();
    Ship& known = m_ships[readAt<uint32_t>(ship, m_game.at().atomId)];
    const uint32_t design = m_calls.id(ship);
    const qint64 now = m_clock.elapsed();
    if (known.design == design && now < known.lookAgain) {
        const auto it = m_read.constFind(known.key);
        if (it != m_read.constEnd())
            return *it;
        if (!known.key) {
            m_none.id = design;
            return m_none;
        }
    }
    known.design = design;
    known.key = 0;
    int parts = 0;
    {
        const HeldDesign held(m_calls, ship);
        parts = held.parts() ? held.parts()->size() : 0;
    }
    known.lookAgain = now + (parts ? kLookAgainMs : kLookSoonMs);
    if (!parts) {
        m_none.id = design;
        return m_none;
    }
    // A design in a studio has no id of its own, so what was read of one says nothing of the next: it is read again each time.
    known.key = uint64_t(design) << 32 | uint32_t(parts);
    auto it = m_read.find(known.key);
    if (it == m_read.end() || !design) {
        const bool isNew = it == m_read.end();
        const int refused = isNew ? 0 : it->refused.size();
        it = m_read.insert(known.key, readDesign(m_calls, ship, m_kinds));
        *fresh = isNew || it->refused.size() != refused;
    }
    return *it;
}

} // namespace ship
