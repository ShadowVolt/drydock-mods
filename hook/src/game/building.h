// SPDX-License-Identifier: MIT
// Building screen tracking, tagged part/walk data isolation, and DaBd::RenderLast vtable hook (API 1.2 / 1.3).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <cstdint>

class Binding;

namespace ship {
struct Face;
}

namespace game {

struct BuildingWalkData
{
    QVector<OsmWalkRoom> rooms;
    QVector<OsmWalkEdge> edges;
    QVector<OsmWalkSpot> spots;
    uint32_t empireId = 0;
    bool isPublicAccess = false;
};

class Buildings
{
public:
    Buildings() = default;
    ~Buildings();
    Buildings(const Buildings&) = delete;
    Buildings& operator=(const Buildings&) = delete;

    // Safely looks up DaBd vtable, DaBd::RenderLast, LockDesign, UnlockDesign, DesignId, and AuBdDesign::Parts.
    // Null-tolerant when any symbol is absent in the bound client build.
    void bind(const Binding& game);

    // Returns a stable nonzero handle for a building (0 for null). It goes by the building's atom id: the client replaces the object of a
    // building it gets news of, and another building may come to lie where one was.
    // Handle space is independent of OsmShip handles.
    OsmBuilding handleFor(const void* bd);
    // Read-only lookup: returns existing handle or 0 without inserting.
    OsmBuilding findHandle(const void* bd) const;
    bool hasCachedParts(OsmBuilding id) const;
    bool hasRuntimeHidden(OsmBuilding id) const;
    bool isRuntimeHidden(OsmBuilding id, uint32_t partId) const;

    // True when the player is currently inside the specified building.
    bool aboard(OsmBuilding id) const;
    void setAboard(OsmBuilding id, bool inside);
    void updateAboard(OsmBuilding id, uint32_t bdAtomId, uint32_t playerParentId);
    void setAboardForTest(OsmBuilding id, bool inside);

    // Reads and caches building parts whose group name may carry a display tag (cachedPackedParts)
    // AND all mod-tagged parts (#osm/#osd, cachedTaggedParts) extending past mayHaveDisplayTag.
    // Returns false safely when any required symbol/offset is absent or LockDesign returns null.
    bool readBuildingParts(const void* bd, const Binding& game, uint32_t* designIdOut, QVector<QByteArray>* packedPartsOut);

    // API 1.3: Stride-safe query for all mod-tagged parts on a building (separate handle space from OsmShip).
    uint32_t partsTagged(OsmBuilding id, const QString& prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) const;
    uint32_t walkRooms(OsmBuilding id, OsmWalkRoom* out, uint32_t stride, uint32_t most) const;
    uint32_t walkEdges(OsmBuilding id, OsmWalkEdge* out, uint32_t stride, uint32_t most) const;
    uint32_t walkSpots(OsmBuilding id, OsmWalkSpot* out, uint32_t stride, uint32_t most) const;
    bool isAccessibleToPlayer(OsmBuilding id, uint32_t playerEmpireId) const;
    uint32_t empireIdOf(OsmBuilding id) const;

    // Test helpers (headless without live DaBd objects).
    void setTaggedPartsForTest(OsmBuilding id, const QVector<OsmTaggedPart>& parts);
    void setWalkDataForTest(OsmBuilding id, const BuildingWalkData& data);

    // Updates the building's origin in planet-local feet (or system-local in space).
    void setOrigin(OsmBuilding id, const float origin[3]);

    // Writes the display face center in planet-local feet (or system-local in space).
    void placeOf(OsmBuilding id, const ship::Face& face, float out[3]) const;

    // Installs / removes a clean vtable swap on DaBd::RenderLast (no-op / false if symbols missing).
    bool installRenderHook(void* replacement, void** originalOut);
    void removeRenderHook();

    void forget(OsmBuilding id);

private:
    struct Entry
    {
        quint64 key = 0;
        bool inside = false;
        float origin[3] = {};
        uint32_t empireId = 0;
        bool isPublicAccess = false;
        bool hasCachedParts = false;
        uint32_t cachedDesignId = 0;
        int cachedPartCount = -1;
        QVector<QByteArray> cachedPackedParts;
        QVector<OsmTaggedPart> cachedTaggedParts;
        QSet<uint32_t> runtimeHiddenParts;
        QVector<OsmWalkRoom> walkRooms;
        QVector<OsmWalkEdge> walkEdges;
        QVector<OsmWalkSpot> walkSpots;
    };

    quintptr m_table = 0;
    quintptr m_origRender = 0;
    quintptr m_installedReplacement = 0;
    int m_renderSlot = -1;
    bool m_hooked = false;

    const void* (*m_lockDesign)(const void*) = nullptr;
    void (*m_unlockDesign)(const void*) = nullptr;
    const void* (*m_designParts)(const void*) = nullptr;
    uint32_t (*m_bdDesignId)(const void*) = nullptr;
    uint32_t (*m_designIdLegacy)(const void*) = nullptr;
    uint32_t (*m_empireId)(const void*) = nullptr;
    QByteArray (*m_partPack)(const void*) = nullptr;
    int m_atomIdOffset = 0;
    int m_partGroupOffset = 0;
    int m_meshTypeSlot = -1;
    int m_meshExtentsSlot = -1;

    quint64 keyOf(const void* bd) const;

    mutable QMutex m_lock;
    OsmBuilding m_nextHandle = 1;
    QHash<quint64, OsmBuilding> m_byKey;
    QHash<OsmBuilding, Entry> m_entries;
};

} // namespace game
