// SPDX-License-Identifier: MIT
// Tagged parts, VAO part-skip, and lit animated 3D mesh drawing (hull + Part_Mesh scope).
#pragma once

#include "osm.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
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

struct OsmmJoint
{
    char name[32] = {};
    int16_t parentIndex = -1;
    float invBind[12] = {};
    float restPos[3] = {};
    float restRot[4] = {0.f, 0.f, 0.f, 1.f};
    float restScale[3] = {1.f, 1.f, 1.f};
};

struct OsmmData
{
    uint32_t version = 0; // 1 = static, 2 = skeletal
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    uint32_t jointCount = 0;
    QVector<float> positions;  // 3 * vertexCount
    QVector<float> normals;    // 3 * vertexCount
    QVector<float> uvs;        // 2 * vertexCount
    QVector<uint32_t> indices; // indexCount
    QVector<uint8_t> boneIdx;  // v2: 4 * vertexCount
    QVector<uint8_t> boneWt;   // v2: 4 * vertexCount
    QVector<OsmmJoint> joints; // v2: jointCount
    QStringList clipNames;     // v2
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
    static constexpr uint32_t kMaxTrianglesPerPack = 200000;
    static constexpr uint64_t kMaxPackBytes = 32ull * 1024ull * 1024ull;
    static constexpr uint32_t kMaxOsmmFileBytes = 4u * 1024u * 1024u;
    static constexpr uint32_t kMaxOsmmJoints = 64u;
    static constexpr uint32_t kMaxOsmmRigTriangles = 50000u;
    static constexpr uint32_t kPartTypeMesh = 1; // Part_Mesh
    static constexpr uint32_t kPartTypeHull = 4; // Part_Hull
    static constexpr double kRebuildMinIntervalSec = 0.1;

    Parts() = default;
    ~Parts();

    // Registers known parts for a ship so tagged(), hide(), and meshOf() enforce scope accurately.
    void registerShipParts(OsmShip ship, const QVector<OsmTaggedPart>& parts);
    void registerRuntimeHidden(OsmShip ship, const QSet<uint32_t>& partIds);
    void registerPartGeometries(OsmShip ship, const QHash<uint16_t, PartGeomData>& geoms);
    void forgetShip(OsmShip ship);

    uint32_t tagged(OsmShip ship, const QString& prefix, OsmTaggedPart* out, uint32_t stride, uint32_t most) const;
    void hide(const QString& modId, OsmShip ship, uint16_t partId, bool hidden);
    bool isHidden(OsmShip ship, uint16_t partId) const;
    bool hasHidden(OsmShip ship) const;
    bool takeRebuildNeeded(OsmShip ship, double nowSec);

    OsmMesh meshOf(const QString& modId, OsmShip ship, uint16_t partId);
    OsmMesh meshCreate(const QString& modId, const OsmMeshDesc* desc);
    OsmMesh meshCreateFromOsmm(const QString& modId, const QByteArray& bytes, const QString& packId = QString(),
                               const uint8_t* texRgba = nullptr, uint32_t texW = 0, uint32_t texH = 0,
                               float emissive = 0.f, bool doubleSided = false);
    bool copyMeshGeometry(OsmMesh mesh, PartGeomData* out) const;
    bool copyMeshGeometryForMod(const QString& modId, OsmMesh mesh, PartGeomData* out) const;
    bool copyMeshTextureForMod(const QString& modId, OsmMesh mesh, QByteArray* outRgba, uint32_t* outW, uint32_t* outH,
                               float* outEmissive = nullptr, bool* outDoubleSided = nullptr) const;
    bool meshOwnedByMod(const QString& modId, OsmMesh mesh) const;
    void meshFree(const QString& modId, OsmMesh mesh);
    void beginDraw(const QString& modId, OsmShip ship);
    void drawMesh(const QString& modId, OsmShip ship, OsmMesh mesh, const float mat4[16], uint32_t tintRgba, float emissive);
    bool partTransform(OsmShip ship, uint16_t partId, float outMat4[16]) const;
    bool hasQueuedDraws(OsmShip ship) const;
    QVector<QueuedMeshDraw> takeDrawQueue(OsmShip ship);
    void renderQueued(OsmShip ship, const double pmv[16], const float ambientRgb[3], const CollectedLight* lights, uint32_t lightCount,
                      const uint32_t* surfaceTex = nullptr, uint32_t surfaceTexCount = 0);

    void stopMod(const QString& modId);

    static bool isAnimatablePartType(uint32_t partType);
    static bool parseOsmm(const QByteArray& bytes, OsmmData* out, QString* why = nullptr);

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
    QHash<OsmShip, QSet<uint32_t>> m_runtimeHidden;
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
