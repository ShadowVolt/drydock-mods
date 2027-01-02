// SPDX-License-Identifier: MIT
#include "building.h"

#include "calls.h"
#include "core/binding.h"
#include "core/swap.h"
#include "design.h"
#include "faces.h"
#include "names.h"
#include "tags.h"
#include "world_nav.h"

#include <QMutexLocker>
#include <QSet>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace game {

namespace {

constexpr const char* kBdRenderLast =
    "_ZN4DaBd10RenderLastERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR10DaAtomListSB_SB_SB_SB_SB_";
constexpr const char* kBdDesignIdLegacy = "_ZNK10AuBdDesign2IdEv";
constexpr uint32_t kMaxTaggedParts = 512;
constexpr uint32_t kMaxWalkItems = 512;

template <class T> uint32_t copyStride(const QVector<T>& items, uint32_t cap, T* out, uint32_t stride, uint32_t most)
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

Buildings::~Buildings()
{
    removeRenderHook();
}

void Buildings::bind(const Binding& game)
{
    removeRenderHook();

    m_table = game.table(names::kBdTable);
    m_origRender = game.fn(kBdRenderLast);
    m_renderSlot = (m_table && m_origRender) ? game.slotOf(names::kBdTable, kBdRenderLast) : -1;
    if (m_renderSlot < 0)
        m_origRender = 0;

    m_lockDesign = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kBdLockDesign));
    m_unlockDesign = reinterpret_cast<void (*)(const void*)>(game.fn(names::kBdUnlockDesign));
    m_designParts = reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kBdDesignParts));
    m_bdDesignId = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kBdDesignId));
    m_designIdLegacy = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(kBdDesignIdLegacy));
    m_empireId = reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kEmpireId));
    m_partPack = reinterpret_cast<QByteArray (*)(const void*)>(game.fn(game::kPartPack));
    m_atomIdOffset = game.at().atomId;
    m_partGroupOffset = game.at().partGroup;
    m_meshTypeSlot = game.slotOf(names::kMeshTable, names::kMeshType);
    m_meshExtentsSlot = game.slotOf(names::kMeshTable, names::kMeshExtents);
}

quint64 Buildings::keyOf(const void* bd) const
{
    const uint32_t atomId = m_atomIdOffset ? ship::readAt<uint32_t>(bd, m_atomIdOffset) : 0u;
    return atomId ? (quint64(1) << 63) | atomId : quint64(reinterpret_cast<quintptr>(bd));
}

OsmBuilding Buildings::handleFor(const void* bd)
{
    if (!bd)
        return 0;
    const quint64 key = keyOf(bd);

    QMutexLocker locker(&m_lock);
    const auto it = m_byKey.constFind(key);
    if (it != m_byKey.constEnd())
        return it.value();

    OsmBuilding id = m_nextHandle++;
    if (id == 0)
        id = m_nextHandle++;
    Entry entry;
    entry.key = key;
    m_byKey.insert(key, id);
    m_entries.insert(id, entry);
    return id;
}

OsmBuilding Buildings::findHandle(const void* bd) const
{
    if (!bd)
        return 0;
    QMutexLocker locker(&m_lock);
    return m_byKey.value(keyOf(bd), 0);
}

bool Buildings::hasCachedParts(OsmBuilding id) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    return it != m_entries.constEnd() && it.value().hasCachedParts;
}

bool Buildings::hasRuntimeHidden(OsmBuilding id) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    return it != m_entries.constEnd() && !it.value().runtimeHiddenParts.isEmpty();
}

bool Buildings::isRuntimeHidden(OsmBuilding id, uint32_t partId) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    return it != m_entries.constEnd() && it.value().runtimeHiddenParts.contains(partId);
}

bool Buildings::aboard(OsmBuilding id) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return false;
    return it.value().inside;
}

void Buildings::setAboard(OsmBuilding id, bool inside)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    Entry& entry = m_entries[id];
    entry.inside = inside;
}

void Buildings::updateAboard(OsmBuilding id, uint32_t bdAtomId, uint32_t playerParentId)
{
    setAboard(id, bdAtomId != 0 && playerParentId == bdAtomId);
}

void Buildings::setAboardForTest(OsmBuilding id, bool inside)
{
    setAboard(id, inside);
}

bool Buildings::readBuildingParts(const void* bd, const Binding& game, uint32_t* designIdOut, QVector<QByteArray>* packedPartsOut)
{
    if (!bd || (!designIdOut && !packedPartsOut))
        return false;

    const auto lockFn = m_lockDesign ? m_lockDesign : reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kBdLockDesign));
    const auto unlockFn = m_unlockDesign ? m_unlockDesign : reinterpret_cast<void (*)(const void*)>(game.fn(names::kBdUnlockDesign));
    const auto partsFn = m_designParts ? m_designParts : reinterpret_cast<const void* (*)(const void*)>(game.fn(names::kBdDesignParts));
    const auto bdIdFn = m_bdDesignId ? m_bdDesignId : reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kBdDesignId));
    const auto legacyIdFn = m_designIdLegacy ? m_designIdLegacy : reinterpret_cast<uint32_t (*)(const void*)>(game.fn(kBdDesignIdLegacy));
    const auto packFn = m_partPack ? m_partPack : reinterpret_cast<QByteArray (*)(const void*)>(game.fn(game::kPartPack));
    const int groupOff = m_partGroupOffset ? m_partGroupOffset : game.at().partGroup;
    const int typeSlot = m_meshTypeSlot >= 0 ? m_meshTypeSlot : game.slotOf(names::kMeshTable, names::kMeshType);
    const int extentsSlot = m_meshExtentsSlot >= 0 ? m_meshExtentsSlot : game.slotOf(names::kMeshTable, names::kMeshExtents);

    if (!lockFn || !unlockFn || !partsFn || !packFn || groupOff <= 0)
        return false;

    struct UnlockGuard
    {
        void (*fn)(const void*) = nullptr;
        const void* bd = nullptr;
        ~UnlockGuard()
        {
            if (fn && bd)
                fn(bd);
        }
    };

    const void* const design = lockFn(bd);
    const UnlockGuard unlock{unlockFn, bd};
    if (!design)
        return false;

    const auto* parts = static_cast<const QHash<quint16, const void*>*>(partsFn(design));
    if (!parts)
        return false;
    const int partCount = parts->size();
    if (partCount < 0 || partCount > 0x10000)
        return false;

    const uint32_t designId = bdIdFn ? bdIdFn(bd) : (legacyIdFn ? legacyIdFn(design) : 0u);
    const auto empireFn = m_empireId ? m_empireId : reinterpret_cast<uint32_t (*)(const void*)>(game.fn(names::kEmpireId));
    const uint32_t empireId = empireFn ? empireFn(bd) : 0u;
    const OsmBuilding id = handleFor(bd);

    if (id != 0) {
        QMutexLocker locker(&m_lock);
        const auto it = m_entries.constFind(id);
        if (it != m_entries.constEnd() && it.value().hasCachedParts && it.value().cachedPartCount == partCount &&
            (designId != 0 && it.value().cachedDesignId == designId)) {
            if (designIdOut)
                *designIdOut = it.value().cachedDesignId;
            if (packedPartsOut)
                *packedPartsOut = it.value().cachedPackedParts;
            return true;
        }
    }

    QVector<QByteArray> packed;
    QVector<OsmTaggedPart> tagged;
    QSet<uint32_t> runtimeHidden;
    QVector<OsmWalkRoom> rooms;
    QVector<OsmWalkEdge> edges;
    QVector<OsmWalkSpot> spots;
    const QSet<QString> hiddenPrefixes = ship::runtimeHiddenPrefixes();
    uint32_t nextEdgeId = 1u;

    for (auto it = parts->cbegin(); it != parts->cend(); ++it) {
        const void* const part = it.value();
        if (!part)
            continue;
        const QString& group = *reinterpret_cast<const QString*>(static_cast<const char*>(part) + groupOff);
        const int partType = typeSlot >= 0 ? (ship::entryOf<int (*)(const void*)>(part, typeSlot)(part) & 0xff) : 0;
        const bool isWalkPackType = (partType == 6 || partType == 9 || partType == 72 || partType == 73 || partType == 74);
        const bool needsMarkerPack = (partType == 1 && !ship::systemMarkerKey(group).isEmpty());

        QByteArray partBytes;
        const bool wantPack = ship::mayHaveDisplayTag(group) || isWalkPackType || needsMarkerPack;
        if (wantPack) {
            partBytes = packFn(part);
            if (ship::mayHaveDisplayTag(group))
                packed.append(partBytes);
        }

        ship::ParsedWalkPart parsed;
        const bool hasParsed = !partBytes.isEmpty() && ship::parsePackedWalkPart(partBytes, &parsed);
        const bool isBitHide = hasParsed ? parsed.isHidden : false;
        if (ship::isRuntimeHiddenPart(partType, group, isBitHide, hiddenPrefixes))
            runtimeHidden.insert(uint32_t(it.key()));

        ship::Point low = {}, high = {};
        const bool hasExtents = extentsSlot >= 0 && ship::entryOf<bool (*)(const void*, ship::Point*, ship::Point*)>(part, extentsSlot)(part, &low, &high);
        const float bboxMin[3] = {float(low.x), float(low.y), float(low.z)};
        const float bboxMax[3] = {float(high.x), float(high.y), float(high.z)};

        const bool isAnyModTagged = ship::mayHaveTag(group) ||
                                    group.contains(QLatin1String("#osm"), Qt::CaseInsensitive) ||
                                    group.contains(QLatin1String("#osd"), Qt::CaseInsensitive);
        if (isAnyModTagged && uint32_t(tagged.size()) < kMaxTaggedParts) {
            OsmTaggedPart tp = {};
            tp.part = it.key();
            tp.part_type = uint32_t(partType);
            tp.is_room = ship::isRoomPartType(partType) ? 1u : 0u;
            if (hasExtents) {
                std::memcpy(tp.min, bboxMin, sizeof(tp.min));
                std::memcpy(tp.max, bboxMax, sizeof(tp.max));
            }
            ship::putText(tp.group, group);
            tagged.append(tp);
        }

        if (ship::isRoomPartType(partType) && uint32_t(rooms.size()) < kMaxWalkItems) {
            OsmWalkRoom r = {};
            r.room_id = it.key();
            r.room_type = uint32_t(partType);
            r.gravity_type = (partType == 72 && hasParsed) ? parsed.gravityType : 1u;
            if (partType == 72 && hasParsed) {
                std::copy(parsed.gravityUp.begin(), parsed.gravityUp.end(), r.gravity_up);
                r.access = parsed.access;
            } else {
                r.gravity_up[2] = 1.f;
            }
            r.air = 1.f;
            if (hasExtents) {
                std::memcpy(r.bbox_min, bboxMin, sizeof(r.bbox_min));
                std::memcpy(r.bbox_max, bboxMax, sizeof(r.bbox_max));
            }
            const QString roomName = group.section(QLatin1Char('#'), 0, 0).trimmed();
            ship::putText(r.name, roomName.isEmpty() ? QStringLiteral("Room %1").arg(it.key()) : roomName);
            rooms.append(r);
        } else if (isWalkPackType && hasParsed && !parsed.isOmitted) {
            ship::appendWalkEdgesForPart(it.key(), parsed, hasExtents, bboxMin, bboxMax, &nextEdgeId, &edges);
        }

        if (spotKindForPart(partType) != OSM_SPOT_GENERIC && uint32_t(spots.size()) < kMaxWalkItems) {
            const std::array<float, 3> pos = hasExtents
                ? std::array<float, 3>{float((low.x + high.x) * 0.5), float((low.y + high.y) * 0.5), float((low.z + high.z) * 0.5)}
                : std::array<float, 3>{0.f, 0.f, 0.f};
            spots.append(makeSpotForPart(uint32_t(spots.size() + 1), uint32_t(partType), 0u, pos, {0.f, 1.f, 0.f}, it.key()));
        }
    }
    // Resolve smallest containing room_id for every spot and edge endpoint once all rooms are known.
    for (OsmWalkSpot& sp : spots)
        sp.room_id = ship::smallestContainingRoomId(rooms, sp.pos);
    for (OsmWalkEdge& ed : edges) {
        ed.from_room = ship::smallestContainingRoomId(rooms, ed.p0);
        ed.to_room = ship::smallestContainingRoomId(rooms, ed.p1);
    }

    std::sort(tagged.begin(), tagged.end(), [](const OsmTaggedPart& a, const OsmTaggedPart& b) { return a.part < b.part; });
    std::sort(rooms.begin(), rooms.end(), [](const OsmWalkRoom& a, const OsmWalkRoom& b) { return a.room_id < b.room_id; });
    std::sort(edges.begin(), edges.end(), [](const OsmWalkEdge& a, const OsmWalkEdge& b) {
        if (a.part_id != b.part_id) return a.part_id < b.part_id;
        return a.stop_index < b.stop_index;
    });
    std::sort(spots.begin(), spots.end(), [](const OsmWalkSpot& a, const OsmWalkSpot& b) { return a.part_id < b.part_id; });

    if (id != 0) {
        QMutexLocker locker(&m_lock);
        Entry& entry = m_entries[id];
        entry.empireId = empireId;
        entry.hasCachedParts = true;
        entry.cachedDesignId = designId;
        entry.cachedPartCount = partCount;
        entry.cachedPackedParts = packed;
        entry.cachedTaggedParts = std::move(tagged);
        entry.runtimeHiddenParts = std::move(runtimeHidden);
        entry.walkRooms = std::move(rooms);
        entry.walkEdges = std::move(edges);
        entry.walkSpots = std::move(spots);
    }

    if (designIdOut)
        *designIdOut = designId;
    if (packedPartsOut)
        *packedPartsOut = std::move(packed);
    return true;
}

uint32_t Buildings::partsTagged(OsmBuilding id, const QString& prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) const
{
    if (!id)
        return 0;
    QVector<OsmTaggedPart> matched;
    {
        QMutexLocker locker(&m_lock);
        const auto it = m_entries.constFind(id);
        if (it == m_entries.constEnd())
            return 0;
        for (const OsmTaggedPart& p : it.value().cachedTaggedParts) {
            if (prefix.isEmpty()) {
                matched.append(p);
                continue;
            }
            const QString grp = QString::fromUtf8(p.group);
            for (const QString& tok : grp.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                if (tok.startsWith(prefix, Qt::CaseInsensitive)) {
                    matched.append(p);
                    break;
                }
            }
        }
    }
    return copyStride(matched, kMaxTaggedParts, out, stride, most);
}

uint32_t Buildings::walkRooms(OsmBuilding id, OsmWalkRoom* out, uint32_t stride, uint32_t most) const
{
    if (!id)
        return 0;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return 0;
    return copyStride(it.value().walkRooms, kMaxWalkItems, out, stride, most);
}

uint32_t Buildings::walkEdges(OsmBuilding id, OsmWalkEdge* out, uint32_t stride, uint32_t most) const
{
    if (!id)
        return 0;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return 0;
    return copyStride(it.value().walkEdges, kMaxWalkItems, out, stride, most);
}

uint32_t Buildings::walkSpots(OsmBuilding id, OsmWalkSpot* out, uint32_t stride, uint32_t most) const
{
    if (!id)
        return 0;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return 0;
    return copyStride(it.value().walkSpots, kMaxWalkItems, out, stride, most);
}

bool Buildings::isAccessibleToPlayer(OsmBuilding id, uint32_t playerEmpireId) const
{
    if (!id)
        return false;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    if (it == m_entries.constEnd())
        return false;
    if (it.value().inside || it.value().isPublicAccess)
        return true;
    return playerEmpireId != 0 && it.value().empireId == playerEmpireId;
}

uint32_t Buildings::empireIdOf(OsmBuilding id) const
{
    if (!id)
        return 0;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.constFind(id);
    return it == m_entries.constEnd() ? 0u : it.value().empireId;
}

void Buildings::setTaggedPartsForTest(OsmBuilding id, const QVector<OsmTaggedPart>& parts)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    m_entries[id].cachedTaggedParts = parts;
}

void Buildings::setWalkDataForTest(OsmBuilding id, const BuildingWalkData& data)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    Entry& entry = m_entries[id];
    entry.walkRooms = data.rooms;
    entry.walkEdges = data.edges;
    entry.walkSpots = data.spots;
    entry.empireId = data.empireId;
    entry.isPublicAccess = data.isPublicAccess;
}

void Buildings::setOrigin(OsmBuilding id, const float origin[3])
{
    if (!id || !origin)
        return;
    QMutexLocker locker(&m_lock);
    Entry& entry = m_entries[id];
    for (int i = 0; i < 3; ++i)
        entry.origin[i] = std::isfinite(origin[i]) ? origin[i] : 0.f;
}

void Buildings::placeOf(OsmBuilding id, const ship::Face& face, float out[3]) const
{
    if (!out)
        return;
    float ox = 0.f, oy = 0.f, oz = 0.f;
    if (id) {
        QMutexLocker locker(&m_lock);
        const auto it = m_entries.constFind(id);
        if (it != m_entries.constEnd()) {
            ox = it.value().origin[0];
            oy = it.value().origin[1];
            oz = it.value().origin[2];
        }
    }
    const double raw[3] = {
        double(ox) + face.toShip[3],
        double(oy) + face.toShip[7],
        double(oz) + face.toShip[11],
    };
    for (int i = 0; i < 3; ++i)
        out[i] = std::isfinite(raw[i]) ? float(raw[i]) : 0.f;
}

bool Buildings::installRenderHook(void* replacement, void** originalOut)
{
    if (!replacement || !m_table || m_renderSlot < 0 || !m_origRender || m_hooked)
        return false;

    QString why;
    if (!swapSlot(m_table, m_renderSlot, m_origRender, reinterpret_cast<quintptr>(replacement), &why))
        return false;

    m_installedReplacement = reinterpret_cast<quintptr>(replacement);
    m_hooked = true;
    if (originalOut)
        *originalOut = reinterpret_cast<void*>(m_origRender);
    return true;
}

void Buildings::removeRenderHook()
{
    if (!m_hooked)
        return;

    QString why;
    swapSlot(m_table, m_renderSlot, m_installedReplacement, m_origRender, &why);
    m_hooked = false;
    m_installedReplacement = 0;
}

void Buildings::forget(OsmBuilding id)
{
    if (!id)
        return;
    QMutexLocker locker(&m_lock);
    const auto it = m_entries.find(id);
    if (it == m_entries.end())
        return;
    if (it.value().key)
        m_byKey.remove(it.value().key);
    m_entries.erase(it);
}

} // namespace game
