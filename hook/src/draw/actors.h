// SPDX-License-Identifier: MIT
// GPU-instanced skeletal actor renderer and shadow/pass tracking (OSM API 1.3, uses: "actors").
#pragma once

#include "osm.h"

#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>

class Binding;

namespace mods {
class Packs;
}

namespace draw {

class Parts;

enum class LodBucket : uint8_t
{
    Near = 0,
    Mid = 1,
    Far = 2,
};

struct OsmaClipData
{
    uint16_t flags = 0;
    float fps = 0.f;
    uint16_t frames = 0;
    bool loop = false;
    uint8_t jointMode = 0; // 0 = canonical DpBody uint8[jointCount], 1 = named char[32][jointCount]
    float strideFt = 0.f;
    uint16_t jointCount = 0;
    QVector<uint8_t> canonicalJoints;
    QStringList namedJoints;
    QVector<float> poses; // frames * jointCount * 12 (row-major 3x4 affine)
};

struct RetargetMap
{
    QHash<int, QVector<int>> slotFallbacks;
};

struct Mesh3dsGroup
{
    QString name;
    QVector<float> points;  // 3 * count
    QVector<float> weights; // count
};

struct Mesh3dsObject
{
    QString name;
    QVector<float> positions; // 3 * vertCount
    QVector<float> uvs;       // 2 * vertCount
    QVector<float> normals;   // 3 * indexCount (per face corner)
    QVector<uint16_t> indices;
    QHash<QString, QVector<uint16_t>> materials;
    QVector<Mesh3dsGroup> groups;
};

struct Mesh3dsData
{
    QVector<Mesh3dsObject> objects;
};

struct SpeciesMapping
{
    QString resolvedKey;
    bool isDna4Fallback = false;
    int skinFamily = 0; // 0=Skin, 1=Exo, 2=Scales, 3=FurFeathers
};

struct OutfitSpec
{
    uint32_t outfitId = OSM_OUTFIT_CIVILIAN;
    bool isArmoredSuit = false;
    float uOffset = 0.f;
    float uvMin[2] = {0.f, 0.f};
    float uvMax[2] = {0.25f, 1.f};
    QString albedoFile;
    QString maskFile;
    QString bodyMeshPattern;
    QString skullMeshPattern;
};

class ArchetypeLruCache
{
public:
    explicit ArchetypeLruCache(uint64_t maxBytes = 100663296ull);

    // Inserts or updates `key` with byte size `bytes`, returning evicted keys oldest-first.
    // Oversized single entries (> maxBytes) are dropped cleanly without evicting healthy entries.
    QVector<uint64_t> put(uint64_t key, uint64_t bytes);
    bool touch(uint64_t key);
    bool remove(uint64_t key);
    bool contains(uint64_t key) const;
    void clear();

    uint64_t totalBytes() const { return m_totalBytes; }
    uint64_t maxBytes() const { return m_maxBytes; }
    size_t count() const { return m_map.size(); }

private:
    uint64_t m_maxBytes = 100663296ull;
    uint64_t m_totalBytes = 0;
    std::list<std::pair<uint64_t, uint64_t>> m_order;
    std::unordered_map<uint64_t, std::list<std::pair<uint64_t, uint64_t>>::iterator> m_map;
};

class Actors
{
public:
    static constexpr uint64_t kMaxArchetypeVramBytes = 100663296ull;
    static constexpr uint32_t kMaxJoints = 64u;
    static constexpr uint32_t kMaxRigTriangles = 50000u;
    static constexpr uint32_t kCanonicalBoneCount = 61u;
    static constexpr uint32_t kCanonicalClipCount = 14u;
    static constexpr uint32_t kMaxInstancesPerFrame = 4096u;
    static constexpr uint32_t kMaxOsmaFileBytes = 4u * 1024u * 1024u;
    static constexpr uint32_t kMaxAssetBytes = 4u * 1024u * 1024u;
    static constexpr OsmClip kFirstCustomClipHandle = 1024u;
    static constexpr uint32_t kDefaultRightHandBone = 26u;
    static constexpr int kRenderPassNear = 3;

    Actors() = default;
    ~Actors();

    void bind(const Binding& game);
    void setPacks(const mods::Packs* packs);
    void setParts(const Parts* parts);
    void setFrameContext(const void* matrices, const void* sceneAtom);
    void setRetargetMap(const RetargetMap& map);

    struct AcceptedAnchor
    {
        uint32_t actorId = 0u;
        float pos[3] = {};
    };

    OsmArchetype archetypeFromSpecies(const QString& modId, const OsmArchetypeDesc* desc);
    uint32_t archetypeReady(const QString& modId, OsmArchetype arch) const;
    void archetypeFree(const QString& modId, OsmArchetype arch);
    OsmClip clipLoad(const QString& modId, const QString& packId, const QString& file);
    uint32_t submit(const QString& modId, uint32_t frameKind, uint32_t frameHandle, const OsmActorInstance* list, uint32_t stride, uint32_t count,
                    QVector<AcceptedAnchor>* outAcceptedAnchors = nullptr);

    void setFramePass(int pass, const double* projection);
    void captureSunShadows(const void* cascadesA, const void* cascadesB);
    void captureLightShadows(const void* lightShadows);
    void renderShip(OsmShip ship, const void* shipPtr, const double* model, const double* projection);
    void renderWorld(const void* worldAtom, const double* projection);
    void renderShadowDepth(const void* worldAtom, const void* passData);

    void stopMod(const QString& modId);

    // Inspection & cascade-gating helpers (thread-safe, headless-testable).
    uint32_t queuedCount(uint32_t frameKind, uint32_t frameHandle) const;
    uint32_t totalQueuedCount() const;
    uint32_t pendingFreeCount() const;
    uint32_t cachedOutfitCount() const;
    uint32_t archetypeHandBone(const QString& modId, OsmArchetype arch) const;
    uint64_t archetypeOutfitLruId(const QString& modId, OsmArchetype arch) const;
    uint32_t resolveClipRow(const QString& modId, OsmArchetype arch, uint32_t clipId) const;
    void setMatrixHooksForTest(const double* (*lookup)(const void*, const void*), const double* (*identity)(), int atomIdOffset);
    bool resolveAtomModelMatrixForTest(const void* atomPtr, double outModel[16]) const;
    bool archetypePoseSnapshot(const QString& modId, OsmArchetype arch, QVector<float>* outPose,
                               uint32_t* outBoneCount = nullptr, uint32_t* outClipCount = nullptr,
                               uint32_t* outFramesPerClip = nullptr, uint32_t* outPoseVersion = nullptr) const;
    bool handBoneTransform(uint32_t frameKind, uint32_t frameHandle, uint32_t actorId, float outMat4[16]) const;
    bool shadowKeyClaim(uint64_t cascadeKey, uint64_t familyVariantKey);
    void resetShadowCascade(uint64_t cascadeKey);

    struct MorphologyInfo
    {
        uint8_t legPairs = 1u;
        uint8_t armPairs = 1u;
        uint8_t torsoBack = 2u;
        uint8_t torsoWaist = 2u;
        uint8_t neckCount = 1u;
        uint8_t headCount = 1u;
        uint8_t tailCount = 0u;
        bool hasWings = false;
        bool hasArms = true;
        bool shelled = false;
        bool walksOnHands = false;
        float hipHeight = 2.86f;
        float torsoThick = 0.8f;
        float backUpRad = 1.4835f; // ~85 deg upright human default
    };

    // Pure headless helpers for `.osma`, `.3dsN`, retargeting, cloak gating, DNA4 fallback, outfit UV layout, LOD, and GL 3.2 shaders.
    static bool parseOsma(const QByteArray& bytes, OsmaClipData* out, QString* why = nullptr);
    static bool parse3dsN(const QByteArray& bytes, Mesh3dsData* out, QString* why = nullptr);
    static bool sampleOsmaPose(const OsmaClipData& clip, float phase, float* outBones12, uint32_t boneCount);
    static void composeCanonicalFkPose(const float* localDeltas61x12, const float* standBones61x12,
                                         const float* standPivots61x3, float* outBones61x12);
    static void composeCanonicalFkPose(const float* localDeltas61x12, const float* standBones61x12,
                                         const float* standPivots61x3, const MorphologyInfo& morph,
                                         float* outBones61x12);
    static bool parseRetargetMap(const QByteArray& jsonBytes, RetargetMap* out, QString* why = nullptr);
    static bool retargetPose(const float* srcBones12, uint32_t srcCount, const uint8_t* srcPresent,
                             uint32_t dstCount, const RetargetMap* map, float* outDstBones12);
    static int canonicalClipIndexForFile(const QString& file);
    static QString dna3PieceRoleKey(const QString& fileName, const QString& skinType, bool isArmoredSuit);
    static float dna3MatSlotForPiece(const QString& fileName, bool isArmoredSuit);
    static QString suitBaseTexFile(uint32_t outfitKind);
    static QString helmetTexFileForSkin(int skinIdx, uint32_t outfitKind = OSM_OUTFIT_VACSUIT);
    static bool resolveAlbedoRgba(const QByteArray& basePng, const OutfitSpec& outfit,
                                  const QString& modId, const QString& outfitPack,
                                  const QString& outfitTexOverride, const mods::Packs* packs,
                                  QByteArray* outRgba, uint32_t* outW, uint32_t* outH);
    static bool shouldHideForCloak(bool aboard, float amount, float mode);
    static SpeciesMapping resolveSpecies(const QString& speciesKey, uint32_t dnaHash = 0);
    static OutfitSpec resolveOutfit(uint32_t outfitKind, int skinFamily);
    static LodBucket classifyLod(float distanceFt, bool isShip);

    static const char* vertexShaderSource();
    static const char* fragmentShaderSource();
    static const char* shadowVertexShaderSource();
    static const char* shadowFragmentShaderSource();
    static const char* propVertexShaderSource();
    static const char* propFragmentShaderSource();

private:
    struct SkinnedVertex
    {
        float pos[3];
        float norm[3];
        float uv[2];
        float boneIdx[4];
        float boneWt[4];
        float matSlot;
    };

    struct ArchetypeRecord
    {
        OsmArchetype handle = 0;
        QString modId;
        QString outfitPack;
        QString outfitTexOverride;
        SpeciesMapping species;
        OutfitSpec outfit;
        uint32_t chroma = 0;
        uint32_t accentPrimary = 0xffffffffu;
        uint32_t accentSecondary = 0xffffffffu;
        float bodyScale = 1.f;
        uint32_t boneCount = kCanonicalBoneCount;
        uint32_t handBone = kDefaultRightHandBone;
        uint32_t neckBone = 8u;
        uint32_t headBone = 7u;
        float neckPivot[3] = {0.f, 0.f, 4.1f};
        float headPivot[3] = {0.f, 0.f, 4.6f};
        float handRestPivot[3] = {0.f, 0.f, 0.f};
        bool hasStandRig = false;
        float standBones[kCanonicalBoneCount * 12u] = {};
        float standPivots[kCanonicalBoneCount * 3u] = {};
        uint32_t readyState = 0; // 0=building, 1=ready, 2=fallback/evicted
        uint64_t geoPoseBytes = 0;
        uint64_t familyVariantKey = 0;
        uint64_t outfitLruKey = 0;
        uint32_t poseVersion = 1u;
        bool isCustomRig = false;
        QStringList clipNames;
        QHash<QString, int> jointNameToIndex;
        QHash<OsmClip, uint32_t> clipHandleToRow;
        QVector<SkinnedVertex> vertices;
        QVector<uint32_t> indices;
        QVector<float> poseTexRgba32f; // width = boneCount * 3, height = poseClipCount * poseFramesPerClip
        uint32_t poseClipCount = kCanonicalClipCount;
        uint32_t poseFramesPerClip = 16u;
        QByteArray customAlbedoRgba;
        uint32_t customAlbedoW = 0;
        uint32_t customAlbedoH = 0;
        QByteArray helmetRgba;
        uint32_t helmetW = 0;
        uint32_t helmetH = 0;
    };

    struct ClipRecord
    {
        OsmClip handle = 0;
        QString modId;
        QString packId;
        QString file;
        int canonicalIndex = -1;
        OsmaClipData data;
    };

    struct QueuedActor
    {
        QString modId;
        OsmActorInstance inst = {};
    };

    struct HandBoneEntry
    {
        QString modId;
        std::array<float, 16> mat4 = {};
    };

    struct OutfitCacheKey
    {
        QString modId;
        QString packId;
        QString texOverride;
        uint32_t outfitId = 0;
        bool operator==(const OutfitCacheKey& o) const
        {
            return outfitId == o.outfitId && modId == o.modId && packId == o.packId && texOverride == o.texOverride;
        }
    };

    struct FrameBatchKey
    {
        uint32_t frameKind = 0;
        uint32_t frameHandle = 0;
        bool operator==(const FrameBatchKey& o) const { return frameKind == o.frameKind && frameHandle == o.frameHandle; }
    };

    struct ActorKey
    {
        uint32_t frameKind = 0;
        uint32_t frameHandle = 0;
        uint32_t actorId = 0;
        bool operator==(const ActorKey& o) const { return frameKind == o.frameKind && frameHandle == o.frameHandle && actorId == o.actorId; }
    };

    friend inline uint qHash(const OutfitCacheKey& k, uint seed = 0)
    {
        return ::qHash(k.modId, seed) ^ (::qHash(k.packId, seed) * 16777619u) ^
               (::qHash(k.texOverride, seed) * 2166136261u) ^ (k.outfitId * 2654435761u);
    }

    friend inline uint qHash(const FrameBatchKey& k, uint seed = 0)
    {
        return (uint(k.frameKind) * 1315423911u) ^ (uint(k.frameHandle) + seed);
    }

    friend inline uint qHash(const ActorKey& k, uint seed = 0)
    {
        return (uint(k.frameKind) * 2654435761u) ^ (uint(k.frameHandle) * 1315423911u) ^ (uint(k.actorId) + seed);
    }

    static uint64_t packFrameKey(uint32_t frameKind, uint32_t frameHandle)
    {
        return (uint64_t(frameKind) << 32) | uint64_t(frameHandle);
    }

    static uint32_t resolveClipRowLocked(const ArchetypeRecord& arch, uint32_t clipId);
    uint64_t ensureOutfitKeyLocked(const OutfitCacheKey& ock);
    void maybeLoadRetargetLocked(const QString& modId, const QString& packId, const mods::Packs* packs);

    void handleEvictionsLocked(const QVector<uint64_t>& evicted);
    void bakePoseTableLocked(ArchetypeRecord& rec);
    bool resolveAtomModelMatrixLocked(const void* atomPtr, double outModel[16]) const;
    void renderFrameBatch(uint32_t frameKind, uint32_t frameHandle, bool isShip,
                          const double modelCol[16], const double projCol[16],
                          const float eyeLocal[3], const float ambientRgb[3],
                          bool useSunShadow, bool useLightShadow);
    void samplePoseRowLocked(const ArchetypeRecord& arch, uint32_t clipRow, float phase, uint32_t boneIdx, float out12[12]) const;
    void cacheHandBoneTransformLocked(uint32_t frameKind, uint32_t frameHandle, const QueuedActor& qa, const ArchetypeRecord& arch);

    const mods::Packs* m_packs = nullptr;
    const Parts* m_parts = nullptr;

    // Optional bound game helpers (null-safe when absent).
    // DaSc::InteriorAmbientLight returns void (verified in plugin.cpp:153 / names.h:157).
    void (*m_scInteriorAmbientLight)(const void*, const QString*, float*, float*, float*, bool*) = nullptr;
    bool (*m_cloakLook)(const void*, float*, float*) = nullptr;
    const double* (*m_matrixLookup)(const void*, const void*) = nullptr;
    const double* (*m_identityMatrix)() = nullptr;
    int m_scAmbientRgbOffset = 0;
    int m_scIsAboardOffset = 0;
    int m_atomIdOffset = 0;

    mutable QMutex m_lock;
    const void* m_frameMatrices = nullptr;
    const void* m_frameSceneAtom = nullptr;
    bool m_hasExplicitPass = false;
    int m_renderPass = kRenderPassNear;
    bool m_hasPassProjection = false;
    double m_passProjection[16] = {};
    bool m_hasWorldEye = false;
    float m_lastWorldEye[3] = {};
    bool m_hasShipEye = false;
    float m_lastShipEye[3] = {};
    bool m_hasSunShadows = false;
    bool m_hasLightShadows = false;
    uint64_t m_sunShadowStamp = 0;
    uint64_t m_lightShadowStamp = 0;
    uint64_t m_activeShadowStamp = 0;
    QHash<uint64_t, QSet<uint64_t>> m_shadowCascadeKeys;

    bool m_hasDefaultRetargetMap = false;
    RetargetMap m_defaultRetargetMap;
    QHash<QString, RetargetMap> m_retargetByMod;

    ArchetypeLruCache m_lru{kMaxArchetypeVramBytes};
    uint64_t m_nextOutfitLruId = 1ull;
    QHash<OutfitCacheKey, uint64_t> m_outfitKeyToLruId;
    QHash<uint64_t, OutfitCacheKey> m_cachedOutfits;
    OsmArchetype m_nextArchetype = 1;
    OsmClip m_nextClip = kFirstCustomClipHandle;
    QHash<OsmArchetype, ArchetypeRecord> m_archetypes;
    QHash<OsmClip, ClipRecord> m_clips;
    QHash<uint64_t, QVector<QueuedActor>> m_queues;
    QHash<ActorKey, HandBoneEntry> m_handBones;
    QVector<OsmArchetype> m_pendingGlFree;
    QVector<uint64_t> m_pendingOutfitFree;
};

} // namespace draw
