// SPDX-License-Identifier: MIT
// Tagged parts, VAO part-skip, and lit animated 3D mesh drawing (hull + Part_Mesh scope).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVector>

#include <array>
#include <cstdint>

namespace draw {

struct CollectedLight;

struct PartGeomData
{
    QVector<float> positions;
    QVector<float> normals;
    QVector<float> uvs;
    QVector<uint32_t> indices;
    QVector<uint8_t> triTexIndices;
};

struct QueuedMeshDraw
{
    QString modId;
    OsmMesh mesh = 0;
    std::array<float, 16> mat4 = {};
    uint32_t tintRgba = 0xffffffffu;
    float emissive = 0.f;
};

class Parts
{
public:
    static constexpr uint32_t kMaxAnimatedPerShip = 64;
    static constexpr uint32_t kMaxTrianglesPerPack = 100000;
    static constexpr uint64_t kMaxPackBytes = 16ull * 1024ull * 1024ull;
    static constexpr uint32_t kPartTypeMesh = 1; // Part_Mesh
    static constexpr uint32_t kPartTypeHull = 4; // Part_Hull
    static constexpr double kRebuildMinIntervalSec = 0.1;

    Parts() = default;
    ~Parts();

    // Registers known parts for a ship so tagged(), hide(), and meshOf() enforce scope accurately.
    void registerShipParts(OsmShip ship, const QVector<OsmTaggedPart>& parts);
    void registerPartGeometries(OsmShip ship, const QHash<uint16_t, PartGeomData>& geoms);
    void forgetShip(OsmShip ship);

    uint32_t tagged(OsmShip ship, const QString& prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) const;
    void hide(const QString& modId, OsmShip ship, uint16_t partId, bool hidden);
    bool isHidden(OsmShip ship, uint16_t partId) const;
    bool hasHidden(OsmShip ship) const;
    bool takeRebuildNeeded(OsmShip ship, double nowSec);

    OsmMesh meshOf(const QString& modId, OsmShip ship, uint16_t partId);
    OsmMesh meshCreate(const QString& modId, const OsmMeshDesc* desc);
    void meshFree(const QString& modId, OsmMesh mesh);
    void drawMesh(const QString& modId, OsmShip ship, OsmMesh mesh, const float mat4[16], uint32_t tintRgba, float emissive);
    bool partTransform(OsmShip ship, uint16_t partId, float outMat4[16]) const;
    bool hasQueuedDraws(OsmShip ship) const;
    QVector<QueuedMeshDraw> takeDrawQueue(OsmShip ship);
    void renderQueued(OsmShip ship, const double pmv[16], const float ambientRgb[3], const CollectedLight* lights, uint32_t lightCount,
                      const uint32_t* surfaceTex = nullptr, uint32_t surfaceTexCount = 0);

    void stopMod(const QString& modId);

    static bool isAnimatablePartType(uint32_t partType);

private:
    struct MeshRecord
    {
        QString modId;
        QString packId;
        uint32_t triangles = 0;
        uint64_t bytes = 0;
        OsmShip sourceShip = 0;
        uint16_t sourcePart = 0;
        QVector<float> positions;
        QVector<float> normals;
        QVector<float> uvs;
        QVector<uint32_t> indices;
        QVector<uint8_t> triTexIndices;
        QByteArray textureRgba;
        uint32_t textureW = 0;
        uint32_t textureH = 0;
        float emissive = 0.f;
        bool doubleSided = false;
    };

    struct PackBudget
    {
        uint32_t triangles = 0;
        uint64_t bytes = 0;
    };

    mutable QMutex m_lock;
    QHash<OsmShip, QVector<OsmTaggedPart>> m_shipParts;
    QHash<OsmShip, QHash<uint16_t, uint32_t>> m_partTypes;
    QHash<OsmShip, QHash<uint16_t, PartGeomData>> m_partGeoms;
    // modId -> ship -> hidden partIds
    QHash<QString, QHash<OsmShip, QSet<uint16_t>>> m_hidden;
    QSet<OsmShip> m_dirtyShips;
    QHash<OsmShip, double> m_lastRebuild;

    OsmMesh m_nextMesh = 1;
    QHash<OsmMesh, MeshRecord> m_meshes;
    QHash<QString, PackBudget> m_packBudgets;
    QHash<OsmShip, QVector<QueuedMeshDraw>> m_drawQueues;
    QHash<OsmShip, QHash<uint16_t, std::array<float, 16>>> m_partTransforms;
    QHash<QString, QHash<OsmShip, QSet<uint16_t>>> m_modTransformedParts;
};

} // namespace draw
