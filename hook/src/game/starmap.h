// SPDX-License-Identifier: MIT
// Star map read-only access for API 1.2 (osm_map_*).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QVector>

#include <cstdint>

class Binding;

namespace game {

class StarMap
{
public:
    static constexpr uint32_t kMaxStars = 16384u;
    static constexpr uint32_t kMaxLanes = 32768u;
    static constexpr uint32_t kMaxRouteStars = 256u;
    static constexpr uint32_t kMaxGalaxyDim = 2048u;
    static constexpr uint32_t kMaxGalaxyBytes = kMaxGalaxyDim * kMaxGalaxyDim * 4u;

    StarMap() = default;

    void setHideUnnamedSystems(bool hide);
    void setDataForTest(uint32_t version, QVector<OsmMapStar> stars, QVector<OsmMapLane> lanes);
    void setRouteForTest(OsmShip ship, QVector<uint32_t> starIds);
    void setHereForTest(OsmShip ship, const float at[3], uint32_t selectedStar);
    void setGalaxyForTest(uint32_t w, uint32_t h, float radiusPc, float corePc, QByteArray rgba);

    void bind(const Binding& game);

    // Non-blocking refresh from the client's AuStarMapData under tryLockForRead().
    // Safe no-op when unbound, on unverified builds, or when gp_AuGlobal is null.
    void refreshFromClient();

    // Test helper: ingest raw AuStarMapData memory layout (verified 2.0.9.1 / 2.0.9.6 ABI).
    bool refreshFromRawDataForTest(const void* starMapData);

    uint32_t version() const;
    uint32_t stars(OsmMapStar* out, uint32_t stride, uint32_t most) const;
    uint32_t lanes(OsmMapLane* out, uint32_t stride, uint32_t most) const;
    uint32_t route(OsmShip ship, uint32_t* starIds, uint32_t most) const;
    bool here(OsmShip ship, float at[3], uint32_t* selectedStar) const;
    bool galaxy(uint32_t* w, uint32_t* h, float* radiusPc, float* corePc, uint8_t* rgba, uint32_t maxBytes) const;

private:
    struct HereEntry
    {
        float at[3] = {0.f, 0.f, 0.f};
        uint32_t selectedStar = 0;
    };

    bool applyRawStarMapData(const void* starMapData);

    mutable QMutex m_lock;
    bool m_bound = false;
    bool m_isVerifiedClient = false;
    bool m_hideUnnamed = false;
    void** m_gpAuGlobal = nullptr;
    double (*m_galaxyRadius)(int) = nullptr;
    double (*m_galaxyCore)(int) = nullptr;
    uint32_t m_version = 0;
    uint64_t m_lastDigest = 0;
    QVector<OsmMapStar> m_stars;
    QVector<OsmMapLane> m_lanes;
    QHash<OsmShip, QVector<uint32_t>> m_routes;
    QHash<OsmShip, HereEntry> m_here;

    bool m_hasGalaxy = false;
    uint32_t m_galaxyW = 0;
    uint32_t m_galaxyH = 0;
    float m_radiusPc = 0.f;
    float m_corePc = 0.f;
    QByteArray m_galaxyRgba;
};

} // namespace game
