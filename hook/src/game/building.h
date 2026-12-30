// SPDX-License-Identifier: MIT
// Building screen tracking and DaBd::RenderLast vtable hook (API 1.2, D5).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QVector>
#include <QtGlobal>

#include <cstdint>

class Binding;

namespace ship {
struct Face;
}

namespace game {

class Buildings
{
public:
    Buildings() = default;
    ~Buildings();
    Buildings(const Buildings&) = delete;
    Buildings& operator=(const Buildings&) = delete;

    // Safely looks up DaBd vtable, DaBd::RenderLast, LockDesign, UnlockDesign, and AuBdDesign::Parts.
    // Null-tolerant when any symbol is absent in the bound client build.
    void bind(const Binding& game);

    // Returns a stable nonzero handle for a building pointer (0 for null).
    OsmBuilding handleFor(const void* bd);

    // True when the player is currently inside the specified building.
    bool aboard(OsmBuilding id) const;
    void setAboard(OsmBuilding id, bool inside);
    void updateAboard(OsmBuilding id, uint32_t bdAtomId, uint32_t playerParentId);
    void setAboardForTest(OsmBuilding id, bool inside);

    // Reads and caches building parts whose group name may carry a display tag.
    // Returns false safely when any required symbol/offset is absent or LockDesign returns null.
    bool readBuildingParts(const void* bd, const Binding& game, uint32_t* designIdOut, QVector<QByteArray>* packedPartsOut);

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
        const void* ptr = nullptr;
        bool inside = false;
        float origin[3] = {};
        bool hasCachedParts = false;
        uint32_t cachedDesignId = 0;
        int cachedPartCount = -1;
        QVector<QByteArray> cachedPackedParts;
    };

    quintptr m_table = 0;
    quintptr m_origRender = 0;
    quintptr m_installedReplacement = 0;
    int m_renderSlot = -1;
    bool m_hooked = false;

    const void* (*m_lockDesign)(const void*) = nullptr;
    void (*m_unlockDesign)(const void*) = nullptr;
    const void* (*m_designParts)(const void*) = nullptr;
    uint32_t (*m_designId)(const void*) = nullptr;
    QByteArray (*m_partPack)(const void*) = nullptr;
    int m_partGroupOffset = 0;

    mutable QMutex m_lock;
    OsmBuilding m_nextHandle = 1;
    QHash<quintptr, OsmBuilding> m_byPtr;
    QHash<OsmBuilding, Entry> m_entries;
};

} // namespace game
