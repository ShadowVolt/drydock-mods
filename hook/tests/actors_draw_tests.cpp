// SPDX-License-Identifier: MIT
// Headless unit tests for GL 3.2 Core skeletal actor renderer (.osmm v2, .osma, .3dsN, outfits, DNA4, LOD, LRU, shaders, submit, Parts runtimeHidden).
#include "check.h"
#include "draw/actors.h"
#include "draw/parts.h"
#include "mods/packs.h"

#include <QBuffer>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QVector>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {

void appendU8(QByteArray& buf, uint8_t v)
{
    buf.append(char(v));
}

void appendU16(QByteArray& buf, uint16_t v)
{
    buf.append(char(v & 0xffu));
    buf.append(char((v >> 8) & 0xffu));
}

void appendI16(QByteArray& buf, int16_t v)
{
    appendU16(buf, static_cast<uint16_t>(v));
}

void appendU32(QByteArray& buf, uint32_t v)
{
    buf.append(char(v & 0xffu));
    buf.append(char((v >> 8) & 0xffu));
    buf.append(char((v >> 16) & 0xffu));
    buf.append(char((v >> 24) & 0xffu));
}

void appendF32(QByteArray& buf, float v)
{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof u);
    appendU32(buf, u);
}

void appendFixedStr(QByteArray& buf, const char* s, int len)
{
    QByteArray tmp(len, '\0');
    if (s) {
        const size_t n = std::strlen(s);
        std::memcpy(tmp.data(), s, n < size_t(len) ? n : size_t(len));
    }
    buf.append(tmp);
}

void appendIdentity3x4(QByteArray& buf, float tx = 0.f, float ty = 0.f, float tz = 0.f)
{
    const float m[12] = {1.f, 0.f, 0.f, tx, 0.f, 1.f, 0.f, ty, 0.f, 0.f, 1.f, tz};
    for (float f : m)
        appendF32(buf, f);
}

QByteArray make3dsChunk(uint16_t id, const QByteArray& body)
{
    QByteArray out;
    appendU16(out, id);
    appendU32(out, uint32_t(6 + body.size()));
    out.append(body);
    return out;
}

QByteArray buildSynthetic3dsN()
{
    QByteArray verts;
    appendU16(verts, 3u);
    const float pts[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    for (float p : pts) appendF32(verts, p);

    QByteArray uvs;
    appendU16(uvs, 3u);
    const float uvData[6] = {0.f, 0.f, 0.25f, 0.f, 0.f, 1.f};
    for (float u : uvData) appendF32(uvs, u);

    QByteArray faces;
    appendU16(faces, 1u);
    appendU16(faces, 0u);
    appendU16(faces, 1u);
    appendU16(faces, 2u);
    appendU16(faces, 0u); // edge flags
    for (int i = 0; i < 3; ++i) {
        appendF32(faces, 0.f);
        appendF32(faces, 0.f);
        appendF32(faces, 1.f);
    }

    QByteArray grpName("Torso", 6); // includes NUL
    QByteArray grpPts;
    appendU16(grpPts, 1u);
    appendF32(grpPts, 0.f); appendF32(grpPts, 0.f); appendF32(grpPts, 0.f);
    appendF32(grpPts, 1.f);
    const QByteArray grp = make3dsChunk(0x4112, make3dsChunk(0x4113, grpName) + make3dsChunk(0x4114, grpPts));

    const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4110, verts) + make3dsChunk(0x4140, uvs) +
                                                 make3dsChunk(0x4120, faces) + grp);
    QByteArray objBody("0Torso11", 9); // includes NUL
    objBody.append(mesh);
    return make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody)));
}

QByteArray buildOsmmV2(uint32_t jointCount,
                       uint32_t triCount,
                       const int16_t* parents,
                       const uint8_t* boneWeights4 = nullptr,
                       float invBindOverride = 1.f,
                       const char* magic = "OSMM",
                       bool includeClip = true,
                       const char* const* jointNames = nullptr)
{
    const uint32_t vertCount = 4;
    const uint32_t idxCount = triCount * 3;
    const uint32_t clipCount = includeClip ? 1u : 0u;
    QByteArray buf;
    buf.append(magic, 4);
    appendU32(buf, 2u);
    appendU32(buf, vertCount);
    appendU32(buf, idxCount);
    appendU32(buf, jointCount);
    appendU32(buf, clipCount);
    const float pos[12] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f};
    for (float f : pos) appendF32(buf, f);
    for (uint32_t v = 0; v < vertCount; ++v) {
        appendF32(buf, 0.f);
        appendF32(buf, 0.f);
        appendF32(buf, 1.f);
    }
    for (uint32_t v = 0; v < vertCount; ++v) {
        appendF32(buf, float(v & 1u));
        appendF32(buf, float((v >> 1) & 1u));
    }
    for (uint32_t t = 0; t < triCount; ++t) {
        appendU32(buf, 0u);
        appendU32(buf, 1u);
        appendU32(buf, 2u + (t & 1u));
    }
    for (uint32_t v = 0; v < vertCount; ++v) {
        appendU8(buf, 0);
        appendU8(buf, jointCount > 1 ? 1 : 0);
        appendU8(buf, 0);
        appendU8(buf, 0);
    }
    for (uint32_t v = 0; v < vertCount; ++v) {
        if (boneWeights4) {
            appendU8(buf, boneWeights4[0]);
            appendU8(buf, boneWeights4[1]);
            appendU8(buf, boneWeights4[2]);
            appendU8(buf, boneWeights4[3]);
        } else {
            appendU8(buf, 200);
            appendU8(buf, 55);
            appendU8(buf, 0);
            appendU8(buf, 0);
        }
    }
    for (uint32_t j = 0; j < jointCount; ++j) {
        const QByteArray nm = jointNames ? QByteArray(jointNames[j]) : (QByteArray("bone_") + QByteArray::number(j));
        appendFixedStr(buf, nm.constData(), 32);
        appendI16(buf, parents ? parents[j] : (j == 0 ? int16_t(-1) : int16_t(j - 1)));
        appendI16(buf, 0);
        const float ib[12] = {invBindOverride, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        for (float f : ib) appendF32(buf, f);
        appendF32(buf, 0.f); appendF32(buf, 0.f); appendF32(buf, float(j));
        appendF32(buf, 0.f); appendF32(buf, 0.f); appendF32(buf, 0.f); appendF32(buf, 1.f);
        appendF32(buf, 1.f); appendF32(buf, 1.f); appendF32(buf, 1.f);
    }
    if (includeClip) {
        buf.append("idle", 4);
        appendU8(buf, 0);
    }
    return buf;
}

QByteArray buildOsmmV1()
{
    QByteArray buf;
    buf.append("OSMM", 4);
    appendU32(buf, 1u);
    appendU32(buf, 3u);
    appendU32(buf, 3u);
    const float pos[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    const float norm[9] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    const float uv[6] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    for (float f : pos) appendF32(buf, f);
    for (float f : norm) appendF32(buf, f);
    for (float f : uv) appendF32(buf, f);
    appendU32(buf, 0u);
    appendU32(buf, 1u);
    appendU32(buf, 2u);
    return buf;
}

QByteArray buildOsmaV1(float fps, uint16_t frames, uint8_t loop, uint8_t jointMode,
                       const char* magic = "OSMA", bool nanMatrix = false,
                       const char* name0 = "root", const char* name1 = "head",
                       float txBias = 0.f)
{
    const uint16_t jointCount = 2;
    QByteArray buf;
    buf.append(magic, 4);
    appendU16(buf, 1u);
    appendU16(buf, 0u);
    appendF32(buf, fps);
    appendU16(buf, frames);
    appendU8(buf, loop);
    appendU8(buf, jointMode);
    appendF32(buf, 4.0f);
    appendU16(buf, jointCount);
    appendU16(buf, 0u);
    if (jointMode == 0) {
        appendU8(buf, 0);
        appendU8(buf, 5);
    } else {
        appendFixedStr(buf, name0, 32);
        appendFixedStr(buf, name1, 32);
    }
    for (uint16_t f = 0; f < frames; ++f) {
        for (uint16_t j = 0; j < jointCount; ++j) {
            if (nanMatrix && f == 0 && j == 0) {
                const float nan = std::numeric_limits<float>::quiet_NaN();
                const float m[12] = {nan, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
                for (float v : m) appendF32(buf, v);
            } else {
                appendIdentity3x4(buf, txBias + float(f) * 10.f + float(j), float(f) * 2.f, float(j));
            }
        }
    }
    return buf;
}

bool writePackFile(const QDir& dir, QHash<QString, QByteArray>& files, const QString& name, const QByteArray& bytes)
{
    QFile f(dir.filePath(name));
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(bytes);
    f.close();
    files.insert(name, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    return true;
}

bool near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

bool containsStr(const char* haystack, const char* needle)
{
    return haystack && needle && std::strstr(haystack, needle) != nullptr;
}

} // namespace

TEST(osmm_v2_accepts_valid_and_rejects_hostile_inputs)
{
    const int16_t validParents[4] = {-1, 0, 1, 2};
    draw::OsmmData data;
    QString why;
    const QByteArray good = buildOsmmV2(4, 2, validParents);
    CHECK(draw::Parts::parseOsmm(good, &data, &why));
    CHECK(data.version == 2u);
    CHECK(data.jointCount == 4u);
    CHECK(data.joints.size() == 4);
    CHECK(data.positions.size() == 12);
    CHECK(data.indices.size() == 6);
    CHECK(data.boneIdx.size() == 16);
    CHECK(data.boneWt.size() == 16);
    CHECK(data.clipNames.size() == 1 && data.clipNames[0] == QStringLiteral("idle"));

    draw::OsmmData v1;
    CHECK(draw::Parts::parseOsmm(buildOsmmV1(), &v1, &why));
    CHECK(v1.version == 1u && v1.vertexCount == 3u && v1.indexCount == 3u && v1.jointCount == 0u);

    const int16_t selfCycle[4] = {0, 0, 1, 2};
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, selfCycle), &data, &why));
    const int16_t mutualCycle[4] = {-1, 2, 1, 0};
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, mutualCycle), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, nullptr, std::numeric_limits<float>::quiet_NaN()), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, nullptr, std::numeric_limits<float>::infinity()), &data, &why));

    // Strict sum == 255: 254, 256, 200, 260 must all be rejected.
    const uint8_t w254[4] = {200, 54, 0, 0};
    const uint8_t w256[4] = {200, 56, 0, 0};
    const uint8_t badWeightsLow[4] = {100, 100, 0, 0};
    const uint8_t badWeightsHigh[4] = {200, 60, 0, 0};
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, w254), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, w256), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, badWeightsLow), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, badWeightsHigh), &data, &why));

    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 2, validParents, nullptr, 1.f, "NOPE"), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(65, 2, nullptr), &data, &why));
    CHECK(!draw::Parts::parseOsmm(buildOsmmV2(4, 50001, validParents), &data, &why));

    QByteArray trunc = good;
    trunc.chop(17);
    CHECK(!draw::Parts::parseOsmm(trunc, &data, &why));

    // Trailing unvalidated bytes must be rejected.
    QByteArray trailing = good;
    trailing.append("JUNK", 4);
    CHECK(!draw::Parts::parseOsmm(trailing, &data, &why));

    // Cross-mod prop_mesh isolation.
    draw::Parts parts;
    const OsmMesh m1 = parts.meshCreateFromOsmm(QStringLiteral("m1"), good);
    CHECK(m1 != 0);
    draw::PartGeomData geom;
    CHECK(parts.copyMeshGeometryForMod(QStringLiteral("m1"), m1, &geom));
    CHECK(!parts.copyMeshGeometryForMod(QStringLiteral("m2"), m1, &geom));
    CHECK(geom.positions.size() == 12 && geom.indices.size() == 6);
}

TEST(parse_3dsn_valid_and_malformed)
{
    draw::Mesh3dsData md;
    QString why;
    const QByteArray valid = buildSynthetic3dsN();
    CHECK(draw::Actors::parse3dsN(valid, &md, &why));
    CHECK(md.objects.size() == 1);
    CHECK(md.objects[0].name == QStringLiteral("0Torso11"));
    CHECK(md.objects[0].positions.size() == 9);
    CHECK(md.objects[0].uvs.size() == 6);
    CHECK(md.objects[0].indices.size() == 3);
    CHECK(md.objects[0].normals.size() == 9);
    CHECK(md.objects[0].groups.size() == 1 && md.objects[0].groups[0].name == QStringLiteral("Torso"));

    QByteArray trunc = valid;
    trunc.chop(10);
    CHECK(!draw::Actors::parse3dsN(trunc, &md, &why));

    QByteArray badMagic = valid;
    badMagic[0] = 0x11;
    CHECK(!draw::Actors::parse3dsN(badMagic, &md, &why));

    // Oversized face count inside 0x4120.
    {
        QByteArray faces;
        appendU16(faces, 10u); // claims 10 faces (440 bytes) with no payload
        const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4120, faces));
        QByteArray objBody("0Bad", 5);
        objBody.append(mesh);
        CHECK(!draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md, &why));
    }
    // Out-of-range vertex index.
    {
        QByteArray verts;
        appendU16(verts, 2u);
        for (int i = 0; i < 6; ++i) appendF32(verts, 0.f);
        QByteArray faces;
        appendU16(faces, 1u);
        appendU16(faces, 0u); appendU16(faces, 1u); appendU16(faces, 9u); appendU16(faces, 0u);
        for (int i = 0; i < 9; ++i) appendF32(faces, 0.f);
        const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4110, verts) + make3dsChunk(0x4120, faces));
        QByteArray objBody("0BadIdx", 8);
        objBody.append(mesh);
        CHECK(!draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md, &why));
    }
    // Bad subchunk size (< 6).
    {
        QByteArray badSub;
        appendU16(badSub, 0x4110u);
        appendU32(badSub, 3u);
        const QByteArray mesh = make3dsChunk(0x4100, badSub);
        QByteArray objBody("0BadSub", 8);
        objBody.append(mesh);
        CHECK(!draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md, &why));
    }
    // Non-finite float in vertex positions.
    {
        QByteArray verts;
        appendU16(verts, 3u);
        appendF32(verts, std::numeric_limits<float>::quiet_NaN());
        for (int i = 0; i < 8; ++i) appendF32(verts, 0.f);
        QByteArray faces;
        appendU16(faces, 1u);
        appendU16(faces, 0u); appendU16(faces, 1u); appendU16(faces, 2u); appendU16(faces, 0u);
        for (int i = 0; i < 9; ++i) appendF32(faces, 0.f);
        const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4110, verts) + make3dsChunk(0x4120, faces));
        QByteArray objBody("0NaN", 5);
        objBody.append(mesh);
        CHECK(!draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md, &why));
    }

    // L/R limb role separation and PA<skinType>Skull exact matching.
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("0ArmLeft11.3dsN"), QStringLiteral("Skin"), false) == QStringLiteral("arm_left"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("0ArmRight11.3dsN"), QStringLiteral("Skin"), false) == QStringLiteral("arm_right"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("0HandLeft11.3dsN"), QStringLiteral("Skin"), false) == QStringLiteral("hand_left"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("0HandRight11.3dsN"), QStringLiteral("Skin"), false) == QStringLiteral("hand_right"));
    // Numeric PA<0..7>Skull.3dsN matching (reject legacy non-numeric PAExoSkull.3dsN and mismatched indices).
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PAExoSkull.3dsN"), QStringLiteral("Exo"), true).isEmpty());
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PAExoSkull.3dsN"), QStringLiteral("Skin"), true).isEmpty());
    for (int i = 0; i < 8; ++i) {
        const QString file = QStringLiteral("PA%1Skull.3dsN").arg(i);
        CHECK(draw::Actors::dna3PieceRoleKey(file, QString::number(i), true) == QStringLiteral("skull"));
        CHECK(draw::Actors::dna3PieceRoleKey(file, QString::number((i + 1) % 8), true).isEmpty());
        CHECK(near(draw::Actors::dna3MatSlotForPiece(file, true), 2.f));
        CHECK(draw::Actors::helmetTexFileForSkin(i) == QStringLiteral("Vac%1Helmet.png").arg(i));
        CHECK(draw::Actors::helmetTexFileForSkin(i, OSM_OUTFIT_VACSUIT) == QStringLiteral("Vac%1Helmet.png").arg(i));
        CHECK(draw::Actors::helmetTexFileForSkin(i, OSM_OUTFIT_ARMOR) == QStringLiteral("PA%1Helmet0.png").arg(i));
    }
    CHECK(draw::Actors::helmetTexFileForSkin(-3, OSM_OUTFIT_VACSUIT) == QStringLiteral("Vac0Helmet.png"));
    CHECK(draw::Actors::helmetTexFileForSkin(12, OSM_OUTFIT_ARMOR) == QStringLiteral("PA7Helmet0.png"));
    CHECK(draw::Actors::suitBaseTexFile(OSM_OUTFIT_VACSUIT) == QStringLiteral("VacSuit.png"));
    CHECK(draw::Actors::suitBaseTexFile(OSM_OUTFIT_ARMOR) == QStringLiteral("PAMetal.png"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PA0Skull.3dsN"), QStringLiteral("Skin"), true) == QStringLiteral("skull"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PA1Skull.3dsN"), QStringLiteral("Exo"), true) == QStringLiteral("skull"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PA2Skull.3dsN"), QStringLiteral("Scales"), true) == QStringLiteral("skull"));
    CHECK(draw::Actors::dna3PieceRoleKey(QStringLiteral("PA3Skull.3dsN"), QStringLiteral("FurFeathers"), true) == QStringLiteral("skull"));
    CHECK(near(draw::Actors::dna3MatSlotForPiece(QStringLiteral("PATorso.3dsN"), true), 1.f));
    CHECK(near(draw::Actors::dna3MatSlotForPiece(QStringLiteral("PAArmLeft.3dsN"), true), 1.f));
    CHECK(near(draw::Actors::dna3MatSlotForPiece(QStringLiteral("PANeck.3dsN"), true), 1.f));
}

TEST(osma_parse_sample_bake_named_joints_and_retarget)
{
    draw::OsmaClipData clip;
    QString why;
    const QByteArray loopBuf = buildOsmaV1(24.f, 4, 1, 0);
    CHECK(draw::Actors::parseOsma(loopBuf, &clip, &why));
    CHECK(clip.frames == 4 && clip.loop && clip.jointCount == 2);

    float bones[draw::Actors::kCanonicalBoneCount * 12] = {};
    CHECK(draw::Actors::sampleOsmaPose(clip, 0.0f, bones, draw::Actors::kCanonicalBoneCount));
    CHECK(near(bones[0 * 12 + 3], 0.f) && near(bones[5 * 12 + 3], 1.f));
    CHECK(draw::Actors::sampleOsmaPose(clip, 0.5f, bones, draw::Actors::kCanonicalBoneCount));
    CHECK(near(bones[0 * 12 + 3], 20.f) && near(bones[5 * 12 + 3], 21.f));
    CHECK(draw::Actors::sampleOsmaPose(clip, 1.5f, bones, draw::Actors::kCanonicalBoneCount));
    CHECK(near(bones[0 * 12 + 3], 20.f));
    CHECK(draw::Actors::sampleOsmaPose(clip, -0.5f, bones, draw::Actors::kCanonicalBoneCount));
    CHECK(near(bones[0 * 12 + 3], 20.f));

    draw::OsmaClipData oneShot;
    CHECK(draw::Actors::parseOsma(buildOsmaV1(12.f, 2, 0, 0), &oneShot, &why));
    CHECK(draw::Actors::sampleOsmaPose(oneShot, 0.5f, bones, draw::Actors::kCanonicalBoneCount));
    CHECK(near(bones[0 * 12 + 3], 5.f) && near(bones[5 * 12 + 3], 6.f));

    CHECK(!draw::Actors::parseOsma(buildOsmaV1(24.f, 4, 1, 0, "BAD!"), &clip, &why));
    CHECK(!draw::Actors::parseOsma(buildOsmaV1(0.f, 4, 1, 0), &clip, &why));
    CHECK(!draw::Actors::parseOsma(buildOsmaV1(-10.f, 4, 1, 0), &clip, &why));
    CHECK(!draw::Actors::parseOsma(buildOsmaV1(24.f, 0, 1, 0), &clip, &why));
    CHECK(!draw::Actors::parseOsma(buildOsmaV1(24.f, 4, 1, 0, "OSMA", true), &clip, &why));
    QByteArray trunc = loopBuf;
    trunc.chop(12);
    CHECK(!draw::Actors::parseOsma(trunc, &clip, &why));

    // Real .osma baking into poseTexRgba32f + late-loaded clip marks archetype dirty (poseVersion increments).
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QHash<QString, QByteArray> files;
    const QByteArray walkBytes = buildOsmaV1(24.f, 4, 1, 0, "OSMA", false, "root", "head", 7.f);
    const char* rigNames[4] = {"root", "spine", "neck", "head"};
    const int16_t rigParents[4] = {-1, 0, 1, 2};
    const QByteArray rigBytes = buildOsmmV2(4, 2, rigParents, nullptr, 1.f, "OSMM", true, rigNames);
    // Named clip has joints in REVERSED order ("head" first, "root" second) to prove lookup is by name, not index!
    const QByteArray namedIdle = buildOsmaV1(24.f, 2, 1, 1, "OSMA", false, "head", "root", 42.f);
    const QByteArray saluteBytes = buildOsmaV1(24.f, 2, 1, 0, "OSMA", false, "root", "head", 99.f);
    const QByteArray retargetJson = R"({"slots": {"12": [0]}})";
    QImage tinyImg(1, 1, QImage::Format_RGBA8888);
    tinyImg.fill(0xffffffffu);
    QByteArray tinyPng;
    QBuffer tinyBuf(&tinyPng);
    CHECK(tinyBuf.open(QIODevice::WriteOnly));
    CHECK(tinyImg.save(&tinyBuf, "PNG"));
    tinyBuf.close();
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("anim_salute.osma"), saluteBytes));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("anim_walk.osma"), walkBytes));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("bot.osmm"), rigBytes));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("idle.osma"), namedIdle));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("anim_idle.osma"), namedIdle));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("retarget.json"), retargetJson));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("override_a.png"), tinyPng));

    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("npcpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));
    CHECK(packs.registerPack(QStringLiteral("npcpack2"), QStringLiteral("npc"), QDir(tmp.path()), true, files));

    draw::Actors actors;
    actors.setPacks(&packs);

    // Loading anim_salute.osma FIRST must return handle >= 1024 and NEVER hijack OSM_CLIP_WALK (1)!
    const OsmClip saluteHandle = actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("anim_salute.osma"));
    CHECK(saluteHandle >= draw::Actors::kFirstCustomClipHandle);

    OsmArchetypeDesc humDesc = {};
    std::memcpy(humDesc.species_key, "human", 5);
    std::memcpy(humDesc.outfit_pack_id, "npcpack", 7);
    const OsmArchetype hum = actors.archetypeFromSpecies(QStringLiteral("m"), &humDesc);
    CHECK(hum != 0);
    CHECK(actors.archetypeHandBone(QStringLiteral("m"), hum) == 26u);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), hum, OSM_CLIP_WALK) == OSM_CLIP_WALK);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), hum, saluteHandle) == OSM_CLIP_SALUTE);

    // Distinct outfit cache keys across packs and overrides; custom albedo does NOT allocate an untracked m_cachedOutfits entry.
    const uint32_t outfitsAfterHum = actors.cachedOutfitCount();
    OsmArchetypeDesc humPack2 = humDesc;
    std::memcpy(humPack2.outfit_pack_id, "npcpack2", 8);
    const OsmArchetype hum2 = actors.archetypeFromSpecies(QStringLiteral("m"), &humPack2);
    CHECK(hum2 != 0);
    CHECK(actors.archetypeOutfitLruId(QStringLiteral("m"), hum2) != actors.archetypeOutfitLruId(QStringLiteral("m"), hum));
    CHECK(actors.cachedOutfitCount() == outfitsAfterHum + 1u);

    const uint32_t outfitsBeforeOverride = actors.cachedOutfitCount();
    OsmArchetypeDesc humOvr = humDesc;
    std::memcpy(humOvr.outfit_tex_file, "override_a.png", 14);
    const OsmArchetype humOverride = actors.archetypeFromSpecies(QStringLiteral("m"), &humOvr);
    CHECK(humOverride != 0);
    CHECK(actors.archetypeOutfitLruId(QStringLiteral("m"), humOverride) == 0ull);
    CHECK(actors.cachedOutfitCount() == outfitsBeforeOverride);

    QVector<float> poseBefore, poseAfter;
    uint32_t bCnt = 0, cCnt = 0, fCnt = 0, verBefore = 0, verAfter = 0;
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), hum, &poseBefore, &bCnt, &cCnt, &fCnt, &verBefore));

    // retarget.json loaded through bakePoseTableLocked: salute clip fills slot 12 from slot 0 (tx == 99.0)!
    const size_t saluteSlot12TxOff = (size_t(OSM_CLIP_SALUTE * fCnt) * size_t(bCnt * 3u) + 12u * 3u) * 4u + 3u;
    CHECK(near(poseBefore[int(saluteSlot12TxOff)], 99.f));

    // Load anim_walk.osma AFTER archetype exists -> must re-bake and increment poseVersion.
    const OsmClip walkHandle = actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("anim_walk.osma"));
    CHECK(walkHandle >= draw::Actors::kFirstCustomClipHandle);
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), hum, &poseAfter, &bCnt, &cCnt, &fCnt, &verAfter));
    CHECK(verAfter > verBefore);
    const size_t walkTxOff = (size_t(OSM_CLIP_WALK * fCnt) * size_t(bCnt * 3u)) * 4u + 3u;
    CHECK(near(poseAfter[int(walkTxOff)], 7.f));
    // Verify OSM_CLIP_WALK row holds walk (7.0), NOT salute (99.0)!
    CHECK(!near(poseAfter[int(walkTxOff)], 99.f));

    // Custom .osmm v2 rig: named joint resolution maps "head" (clip j=0) to rig bone 3, "root" (clip j=1) to rig bone 0.
    // Test "anim_" stripping via anim_idle.osma matching rig clip name "idle".
    OsmArchetypeDesc botDesc = {};
    std::memcpy(botDesc.custom_pack_id, "npcpack", 7);
    std::memcpy(botDesc.custom_rig_file, "bot.osmm", 8);
    const OsmArchetype bot = actors.archetypeFromSpecies(QStringLiteral("m"), &botDesc);
    CHECK(bot != 0);
    CHECK(actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("anim_idle.osma")) >= draw::Actors::kFirstCustomClipHandle);
    QVector<float> botPose;
    uint32_t botB = 0, botC = 0, botF = 0, botV = 0;
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), bot, &botPose, &botB, &botC, &botF, &botV));
    CHECK(botB == 4u);
    const size_t headTxOff = (size_t(0u) * size_t(botB * 3u) + 3u * 3u) * 4u + 3u;
    const size_t rootTxOff = (size_t(0u) * size_t(botB * 3u) + 0u * 3u) * 4u + 3u;
    CHECK(near(botPose[int(headTxOff)], 42.f));
    CHECK(near(botPose[int(rootTxOff)], 43.f));

    // Test cacheHandBoneTransformLocked clip_a / clip_b sampling (bot has 1 clip row here so rowB clamps to row 0).
    OsmActorInstance handInst = {};
    handInst.actor_id = 55;
    handInst.archetype = bot;
    handInst.xform[0] = 1.f; handInst.xform[5] = 1.f; handInst.xform[10] = 1.f;
    handInst.clip_a = 0u;
    handInst.clip_b = 1u;
    handInst.phase_a = 0.f;
    handInst.phase_b = 0.f;
    handInst.blend = 0.5f;
    handInst.light[3] = -1.f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 33, &handInst, sizeof handInst, 1u) == 1u);
    const double idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.renderShip(33, nullptr, idMat, idMat);
    float handMat[16] = {};
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 33, 55, handMat));
    CHECK(near(handMat[12], 42.f));

    // Also test blend=0.5 across TWO distinct clips on a 2-clip humanoid (clip_a=walk tx=7 -> slot 0, clip_b=salute tx=99 -> slot 0)!
    // Add custom rig with 2 clips to verify true midpoint blend without clamping.
    const QByteArray botWalk = buildOsmaV1(24.f, 2, 1, 1, "OSMA", false, "head", "root", 10.f);
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("walk.osma"), botWalk));
    CHECK(packs.registerPack(QStringLiteral("npcpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));
    const OsmClip botWalkClip = actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("walk.osma"));
    CHECK(botWalkClip >= draw::Actors::kFirstCustomClipHandle);
    handInst.actor_id = 56;
    handInst.clip_a = 0u;
    handInst.clip_b = botWalkClip; // tx=10 at bone 3 ("head")
    handInst.blend = 0.5f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 33, &handInst, sizeof handInst, 1u) == 1u);
    actors.renderShip(33, nullptr, idMat, idMat);
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 33, 56, handMat));
    CHECK(near(handMat[12], 26.f)); // midpoint of 42 and 10!

    // resolveAtomModelMatrixLocked unbound vs bound lookup.
    static double s_idMatrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static double s_atomMatrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 20, 30, 1};
    double outM[16] = {};
    struct FakeAtom { uint32_t pad; uint32_t id; } fakeAtom{0, 777};
    CHECK(!actors.resolveAtomModelMatrixForTest(&fakeAtom, outM));
    auto fakeLookup = [](const void*, const void* idPtr) -> const double* {
        uint32_t id = 0;
        std::memcpy(&id, idPtr, 4);
        return (id == 777u) ? s_atomMatrix : s_idMatrix;
    };
    auto fakeId = []() -> const double* { return s_idMatrix; };
    actors.setMatrixHooksForTest(fakeLookup, fakeId, int(offsetof(FakeAtom, id)));
    actors.setFrameContext(&fakeAtom, &fakeAtom);
    CHECK(actors.resolveAtomModelMatrixForTest(&fakeAtom, outM));
    CHECK(near(float(outM[12]), 10.f) && near(float(outM[13]), 20.f) && near(float(outM[14]), 30.f));
    fakeAtom.id = 888;
    CHECK(!actors.resolveAtomModelMatrixForTest(&fakeAtom, outM));

    // Non-humanoid retargeting.
    draw::RetargetMap rmap;
    const QByteArray rjson = R"({"slots": {"12": [0], "13": [5, 0], "40": [99]}})";
    CHECK(draw::Actors::parseRetargetMap(rjson, &rmap, &why));
    float src[6 * 12] = {};
    src[0 * 12 + 0] = 1.f; src[0 * 12 + 5] = 1.f; src[0 * 12 + 10] = 1.f; src[0 * 12 + 3] = 3.f;
    src[5 * 12 + 0] = 1.f; src[5 * 12 + 5] = 1.f; src[5 * 12 + 10] = 1.f; src[5 * 12 + 3] = 7.f;
    const uint8_t present[6] = {1, 0, 1, 0, 0, 1};
    float dst[61 * 12] = {};
    CHECK(draw::Actors::retargetPose(src, 6, present, 61, &rmap, dst));
    CHECK(near(dst[12 * 12 + 3], 3.f) && near(dst[13 * 12 + 3], 7.f));
    for (int b = 0; b < 61; ++b) {
        for (int k = 0; k < 12; ++k)
            CHECK(std::isfinite(dst[b * 12 + k]));
        CHECK(std::fabs(dst[b * 12 + 0]) + std::fabs(dst[b * 12 + 5]) + std::fabs(dst[b * 12 + 10]) > 0.5f);
    }
}

TEST(dna4_mapping_cloak_and_outfit_uv_layout)
{
    CHECK(draw::Actors::shouldHideForCloak(false, 0.8f, 1.0f));
    CHECK(!draw::Actors::shouldHideForCloak(true, 0.8f, 1.0f));
    CHECK(!draw::Actors::shouldHideForCloak(false, 0.2f, 1.0f));
    CHECK(!draw::Actors::shouldHideForCloak(false, 0.9f, 2.0f));

    const auto d4a = draw::Actors::resolveSpecies(QStringLiteral("AuAnimalia"));
    CHECK(d4a.isDna4Fallback && d4a.resolvedKey == QStringLiteral("human") && d4a.skinFamily == 0);
    const auto d4b = draw::Actors::resolveSpecies(QStringLiteral("DNA4:human"));
    CHECK(d4b.isDna4Fallback && d4b.resolvedKey == QStringLiteral("human"));
    CHECK(draw::Actors::resolveSpecies(QStringLiteral("exo_beetle")).skinFamily == 1);
    CHECK(draw::Actors::resolveSpecies(QStringLiteral("reptile_scales")).skinFamily == 2);
    CHECK(draw::Actors::resolveSpecies(QStringLiteral("fur_lupine")).skinFamily == 3);

    for (uint32_t outfit : {uint32_t(OSM_OUTFIT_CIVILIAN), uint32_t(OSM_OUTFIT_UNIFORM), uint32_t(OSM_OUTFIT_WORKWEAR)}) {
        for (int fam = 0; fam < 4; ++fam) {
            const auto spec = draw::Actors::resolveOutfit(outfit, fam);
            CHECK(!spec.isArmoredSuit);
            CHECK(near(spec.uOffset, float(fam) * 0.25f));
            CHECK(near(spec.uvMin[0], float(fam) * 0.25f));
            CHECK(near(spec.uvMax[0], float(fam + 1) * 0.25f));
            CHECK(spec.bodyMeshPattern == QStringLiteral("[0..7]*.3dsN"));
            CHECK(spec.maskFile.endsWith(QStringLiteral("_mask.png")));
        }
    }
    for (uint32_t outfit : {uint32_t(OSM_OUTFIT_VACSUIT), uint32_t(OSM_OUTFIT_ARMOR)}) {
        for (int fam = 0; fam < 4; ++fam) {
            const auto spec = draw::Actors::resolveOutfit(outfit, fam);
            CHECK(spec.isArmoredSuit);
            CHECK(spec.albedoFile.isEmpty());
            CHECK(spec.maskFile.isEmpty());
            CHECK(near(spec.uOffset, 0.f));
            CHECK(near(spec.uvMin[0], 0.f) && near(spec.uvMax[0], 1.f));
            CHECK(near(spec.uvMin[1], 0.f) && near(spec.uvMax[1], 1.f));
            CHECK(spec.bodyMeshPattern == QStringLiteral("PA*.3dsN"));
            CHECK(spec.skullMeshPattern == QStringLiteral("PA<0..7>Skull.3dsN"));
        }
    }

    // Vanilla suit PNG decodes directly when no pack override is supplied (even with packs == nullptr).
    QImage baseImg(2, 2, QImage::Format_RGBA8888);
    baseImg.fill(QColor(12, 34, 56, 255));
    QByteArray basePng;
    QBuffer baseBuf(&basePng);
    CHECK(baseBuf.open(QIODevice::WriteOnly));
    CHECK(baseImg.save(&baseBuf, "PNG"));
    baseBuf.close();

    QImage overrideImg(2, 2, QImage::Format_RGBA8888);
    overrideImg.fill(QColor(200, 100, 50, 255));
    QByteArray overridePng;
    QBuffer ovBuf(&overridePng);
    CHECK(ovBuf.open(QIODevice::WriteOnly));
    CHECK(overrideImg.save(&ovBuf, "PNG"));
    ovBuf.close();

    QByteArray decodedRgba;
    uint32_t dw = 0, dh = 0;
    for (uint32_t outfit : {uint32_t(OSM_OUTFIT_VACSUIT), uint32_t(OSM_OUTFIT_ARMOR)}) {
        const auto spec = draw::Actors::resolveOutfit(outfit, 0);
        decodedRgba.clear();
        dw = 0; dh = 0;
        CHECK(draw::Actors::resolveAlbedoRgba(basePng, spec, QStringLiteral("m"), QString(), QString(), nullptr, &decodedRgba, &dw, &dh));
        CHECK(dw == 2u && dh == 2u && decodedRgba.size() == 16);
        CHECK(uint8_t(decodedRgba[0]) == 12u && uint8_t(decodedRgba[1]) == 34u && uint8_t(decodedRgba[2]) == 56u && uint8_t(decodedRgba[3]) == 255u);
    }

    // A third-party npc pack override still composites over the vanilla base PNG without requiring a mask.
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QHash<QString, QByteArray> files;
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("custom_suit.png"), overridePng));
    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("suitpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));
    const auto armorSpec = draw::Actors::resolveOutfit(OSM_OUTFIT_ARMOR, 0);
    decodedRgba.clear();
    dw = 0; dh = 0;
    CHECK(draw::Actors::resolveAlbedoRgba(basePng, armorSpec, QStringLiteral("m"), QStringLiteral("suitpack"),
                                          QStringLiteral("custom_suit.png"), &packs, &decodedRgba, &dw, &dh));
    CHECK(dw == 2u && dh == 2u && decodedRgba.size() == 16);
    CHECK(uint8_t(decodedRgba[0]) == 200u && uint8_t(decodedRgba[1]) == 100u && uint8_t(decodedRgba[2]) == 50u && uint8_t(decodedRgba[3]) == 255u);

    // Organic outfits still require packs when no override is supplied.
    const auto civSpec = draw::Actors::resolveOutfit(OSM_OUTFIT_CIVILIAN, 0);
    decodedRgba.clear();
    dw = 0; dh = 0;
    CHECK(!draw::Actors::resolveAlbedoRgba(basePng, civSpec, QStringLiteral("m"), QString(), QString(), nullptr, &decodedRgba, &dw, &dh));
}

TEST(lod_buckets_lru_cache_and_gl32_shaders)
{
    CHECK(draw::Actors::classifyLod(0.f, true) == draw::LodBucket::Near);
    CHECK(draw::Actors::classifyLod(39.9f, true) == draw::LodBucket::Near);
    CHECK(draw::Actors::classifyLod(40.f, true) == draw::LodBucket::Mid);
    CHECK(draw::Actors::classifyLod(150.f, true) == draw::LodBucket::Mid);
    CHECK(draw::Actors::classifyLod(150.1f, true) == draw::LodBucket::Far);
    CHECK(draw::Actors::classifyLod(79.9f, false) == draw::LodBucket::Near);
    CHECK(draw::Actors::classifyLod(80.f, false) == draw::LodBucket::Mid);
    CHECK(draw::Actors::classifyLod(280.f, false) == draw::LodBucket::Mid);
    CHECK(draw::Actors::classifyLod(280.1f, false) == draw::LodBucket::Far);
    CHECK(draw::Actors::classifyLod(std::numeric_limits<float>::quiet_NaN(), false) == draw::LodBucket::Far);

    draw::ArchetypeLruCache cache(draw::Actors::kMaxArchetypeVramBytes);
    CHECK(cache.maxBytes() == 100663296ull);
    CHECK(cache.put(1, 40000000ull).isEmpty());
    CHECK(cache.put(2, 40000000ull).isEmpty());
    CHECK(cache.touch(1));
    const QVector<uint64_t> evicted = cache.put(3, 30000000ull);
    CHECK(evicted.size() == 1 && evicted[0] == 2ull);
    CHECK(cache.contains(1) && !cache.contains(2) && cache.contains(3));
    CHECK(cache.totalBytes() == 70000000ull);
    CHECK(cache.put(9, 120000000ull).isEmpty());
    CHECK(!cache.contains(9) && cache.contains(1) && cache.contains(3));

    const char* vs = draw::Actors::vertexShaderSource();
    const char* fs = draw::Actors::fragmentShaderSource();
    const char* svs = draw::Actors::shadowVertexShaderSource();
    const char* sfs = draw::Actors::shadowFragmentShaderSource();
    const char* pvs = draw::Actors::propVertexShaderSource();
    const char* pfs = draw::Actors::propFragmentShaderSource();
    for (const char* src : {vs, fs, svs, sfs, pvs, pfs}) {
        CHECK(containsStr(src, "#version 150"));
        CHECK(!containsStr(src, "layout(location"));
        CHECK(!containsStr(src, "glVertexAttribDivisor"));
    }
    for (const char* vsrc : {vs, svs, pvs}) {
        CHECK(containsStr(vsrc, "samplerBuffer"));
        CHECK(containsStr(vsrc, "texelFetch"));
        CHECK(containsStr(vsrc, "gl_InstanceID"));
    }
    // Verify Fix Round 1 shader math corrections.
    CHECK(containsStr(vs, "u_mv"));
    CHECK(containsStr(vs, "v_viewDist"));
    CHECK(containsStr(vs, "u_neckPivot"));
    CHECK(containsStr(vs, "u_headPivot"));
    CHECK(containsStr(vs, "v_matSlot"));
    CHECK(containsStr(fs, "u_helmetTex"));
    CHECK(containsStr(fs, "u_hasHelmetTex"));
    CHECK(containsStr(fs, "u_helmetTint"));
    CHECK(containsStr(fs, "v_matSlot > 1.5"));
    CHECK(!containsStr(vs, "length(clipPos.xyz)"));
    CHECK(!containsStr(fs, "max(m.b, 0.35)"));
    CHECK(!containsStr(fs, "gl_FragCoord.xy / 2048.0"));
    CHECK(!containsStr(fs, "length(v_worldPos)"));

    // renderFrameBatch must apply a neutral u_helmetTint (1.f, 1.f, 1.f) with no armor darkening hack.
    const QByteArray actorsCpp = check::file(QStringLiteral("hook/src/draw/actors.cpp"));
    CHECK(actorsCpp.contains("gl.Uniform3f(st->uHelmetTint, 1.f, 1.f, 1.f);"));
    CHECK(!actorsCpp.contains("isArmor ?"));
    CHECK(!actorsCpp.contains("0.36f"));
    CHECK(!actorsCpp.contains("0.39f"));
}

TEST(actors_submit_bounds_cap_pending_free_and_stop_mod)
{
    draw::Actors actors;

    OsmArchetypeDesc descA = {};
    std::memcpy(descA.species_key, "human", 5);
    descA.outfit_kind = OSM_OUTFIT_UNIFORM;
    OsmArchetypeDesc descB = {};
    std::memcpy(descB.species_key, "AuAnimalia", 10);
    descB.outfit_kind = OSM_OUTFIT_VACSUIT;

    const OsmArchetype archA = actors.archetypeFromSpecies(QStringLiteral("modA"), &descA);
    const OsmArchetype archB = actors.archetypeFromSpecies(QStringLiteral("modB"), &descB);
    CHECK(archA != 0 && archB != 0 && archA != archB);
    CHECK(actors.archetypeReady(QStringLiteral("modA"), archA) == 1u);
    CHECK(actors.archetypeReady(QStringLiteral("modB"), archB) == 1u);

    OsmActorInstance instA = {};
    instA.actor_id = 101;
    instA.archetype = archA;
    instA.xform[0] = 1.f; instA.xform[5] = 1.f; instA.xform[10] = 1.f;
    instA.light[3] = -1.f;
    instA.flags = OSM_ACTOR_CAST_SHADOW;

    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 10, nullptr, sizeof(OsmActorInstance), 1) == 0u);
    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 10, &instA, 16u, 1) == 0u);
    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 10, &instA, sizeof(OsmActorInstance), 0u) == 0u);
    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 10, &instA, 0x80000000u, 4u) == 0u);
    CHECK(actors.totalQueuedCount() == 0u);

    // Submit cap test: modB fills 4090 slots; modA submitting 10 must return 6 (actual appended), not 10!
    QVector<OsmActorInstance> bigB(4090, instA);
    for (int i = 0; i < bigB.size(); ++i) {
        bigB[i].actor_id = uint32_t(1000 + i);
        bigB[i].archetype = archB;
    }
    CHECK(actors.submit(QStringLiteral("modB"), OSM_FRAME_SHIP, 77, bigB.constData(), sizeof(OsmActorInstance), uint32_t(bigB.size())) == 4090u);
    QVector<OsmActorInstance> smallA(10, instA);
    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 77, smallA.constData(), sizeof(OsmActorInstance), uint32_t(smallA.size())) == 6u);
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 77) == draw::Actors::kMaxInstancesPerFrame);

    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 10, &instA, sizeof(OsmActorInstance), 1u) == 1u);
    OsmActorInstance instAStation = instA;
    instAStation.actor_id = 102;
    CHECK(actors.submit(QStringLiteral("modA"), OSM_FRAME_SHIP, 20, &instAStation, sizeof(OsmActorInstance), 1u) == 1u);

    OsmActorInstance instB = instA;
    instB.actor_id = 201;
    instB.archetype = archB;
    CHECK(actors.submit(QStringLiteral("modB"), OSM_FRAME_WORLD, 99, &instB, sizeof(OsmActorInstance), 1u) == 1u);

    CHECK(actors.shadowKeyClaim(1ull, 0x1001ull));
    CHECK(!actors.shadowKeyClaim(1ull, 0x1001ull));
    CHECK(actors.shadowKeyClaim(1ull, 0x1002ull));
    CHECK(actors.shadowKeyClaim(2ull, 0x1001ull));

    actors.stopMod(QStringLiteral("modA"));
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 10) == 0u);
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 20) == 0u);
    CHECK(actors.archetypeReady(QStringLiteral("modA"), archA) == 0u);
    CHECK(actors.queuedCount(OSM_FRAME_WORLD, 99) == 1u);
    CHECK(actors.archetypeReady(QStringLiteral("modB"), archB) == 1u);

    // Pending GL free queue must NOT be drained when no GL context is current (even on empty queue renderShip).
    const uint32_t pendingBefore = actors.pendingFreeCount();
    CHECK(pendingBefore > 0u);
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.renderShip(10, nullptr, id, id);
    CHECK(actors.pendingFreeCount() == pendingBefore);

    // Armored suits without an override do not consume a mod outfit LRU slot.
    CHECK(actors.archetypeOutfitLruId(QStringLiteral("modB"), archB) == 0ull);

    // 10 distinct mod outfits (> 48 MB total): evicted outfit clears outfitLruKey on its live archetype and never resurrects untracked.
    draw::Actors evActors;
    QVector<OsmArchetype> created;
    const uint32_t modOutfits[3] = {OSM_OUTFIT_CIVILIAN, OSM_OUTFIT_UNIFORM, OSM_OUTFIT_WORKWEAR};
    for (int i = 0; i < 10; ++i) {
        OsmArchetypeDesc d = {};
        std::memcpy(d.species_key, "human", 5);
        d.outfit_kind = modOutfits[i % 3];
        const QByteArray pk = QByteArray("pack_") + QByteArray::number(i);
        std::memcpy(d.outfit_pack_id, pk.constData(), size_t(pk.size()));
        const OsmArchetype h = evActors.archetypeFromSpecies(QStringLiteral("evmod"), &d);
        CHECK(h != 0);
        created.append(h);
    }
    CHECK(evActors.archetypeOutfitLruId(QStringLiteral("evmod"), created[0]) == 0ull);
    CHECK(evActors.archetypeOutfitLruId(QStringLiteral("evmod"), created[9]) != 0ull);
    CHECK(evActors.cachedOutfitCount() < 10u);
    evActors.stopMod(QStringLiteral("evmod"));
    CHECK(evActors.cachedOutfitCount() == 0u);
}

TEST(parts_runtime_hidden_exceeds_64_cap_and_triggers_rebuild)
{
    draw::Parts parts;
    const OsmShip ship = 7;

    QSet<uint32_t> markers;
    for (uint32_t id = 1000; id < 1080; ++id)
        markers.insert(id);
    parts.registerRuntimeHidden(ship, markers);

    CHECK(parts.hasHidden(ship));
    CHECK(parts.isHidden(ship, 1000));
    CHECK(parts.isHidden(ship, 1079));
    CHECK(!parts.isHidden(ship, 999));
    CHECK(parts.takeRebuildNeeded(ship, 1.0));
    CHECK(!parts.takeRebuildNeeded(ship, 1.2));

    parts.hide(QStringLiteral("pfx"), ship, 50, true);
    CHECK(parts.isHidden(ship, 50));
    parts.stopMod(QStringLiteral("pfx"));
    CHECK(!parts.isHidden(ship, 50));
    CHECK(parts.hasHidden(ship));
    CHECK(parts.isHidden(ship, 1000));
    CHECK(parts.isHidden(ship, 1079));

    parts.registerRuntimeHidden(ship, {});
    CHECK(!parts.hasHidden(ship));
    CHECK(!parts.isHidden(ship, 1000));
    CHECK(parts.takeRebuildNeeded(ship, 2.0));
}

TEST(actors_set_frame_pass_null_clears_projection_and_4mib_messages)
{
    draw::Actors actors;
    const double proj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.setFramePass(3, proj);
    actors.setFramePass(3, nullptr);
    actors.renderWorld(nullptr, nullptr);

    const QByteArray actorsCpp = check::file(QStringLiteral("hook/src/draw/actors.cpp"));
    CHECK(actorsCpp.contains("m_hasPassProjection = false;"));
    CHECK(actorsCpp.contains("3dsN exceeds 4 MiB cap"));
    CHECK(actorsCpp.contains("osma exceeds 4 MiB cap"));
    CHECK(!actorsCpp.contains("exceeds 2 MiB cap"));
}

TEST(canonical_fk_pose_keeps_standing_and_sitting_joints_welded)
{
    constexpr uint32_t B = draw::Actors::kCanonicalBoneCount;
    float standBones[B * 12u] = {};
    float standPivots[B * 3u] = {};
    float deltas[B * 12u] = {};
    float out[B * 12u] = {};

    for (uint32_t b = 0; b < B; ++b) {
        standBones[b * 12u + 0] = 1.f; standBones[b * 12u + 5] = 1.f; standBones[b * 12u + 10] = 1.f;
        deltas[b * 12u + 0] = 1.f; deltas[b * 12u + 5] = 1.f; deltas[b * 12u + 10] = 1.f;
        standPivots[b * 3u + 2] = 2.95f;
    }
    // Stand left thigh hip at (-0.38, 0, 2.95), knee at (-0.38, 0, 1.62), ankle at (-0.38, 0, 0.30).
    standPivots[43 * 3 + 0] = -0.38f; standPivots[43 * 3 + 1] = 0.f; standPivots[43 * 3 + 2] = 2.95f;
    standPivots[42 * 3 + 0] = -0.38f; standPivots[42 * 3 + 1] = 0.f; standPivots[42 * 3 + 2] = 1.62f;
    standPivots[41 * 3 + 0] = -0.38f; standPivots[41 * 3 + 1] = 0.f; standPivots[41 * 3 + 2] = 0.30f;

    // Identity deltas preserve exact standing bones.
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, out);
    for (uint32_t b = 0; b < B; ++b) {
        CHECK(near(out[b * 12 + 0], 1.f) && near(out[b * 12 + 5], 1.f) && near(out[b * 12 + 10], 1.f));
        CHECK(near(out[b * 12 + 3], 0.f) && near(out[b * 12 + 7], 0.f) && near(out[b * 12 + 11], 0.f));
    }

    // Apply pelvis drop (-1.15 ft) and 90-deg forward thigh pitch (+X) + 90-deg knee bend (-X).
    // With right-handed rotX(+90 deg), hanging (0, 0, -1.33) rotates forward to (0, +1.33, 0).
    deltas[0 * 12 + 11] = -1.15f;
    deltas[43 * 12 + 5] = 0.f; deltas[43 * 12 + 6] = -1.f;
    deltas[43 * 12 + 9] = 1.f; deltas[43 * 12 + 10] = 0.f;
    deltas[42 * 12 + 5] = 0.f; deltas[42 * 12 + 6] = 1.f;
    deltas[42 * 12 + 9] = -1.f; deltas[42 * 12 + 10] = 0.f;

    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, out);
    auto apply = [&](uint32_t b, float px, float py, float pz, float r[3]) {
        const float* m = out + b * 12u;
        r[0] = m[0] * px + m[1] * py + m[2] * pz + m[3];
        r[1] = m[4] * px + m[5] * py + m[6] * pz + m[7];
        r[2] = m[8] * px + m[9] * py + m[10] * pz + m[11];
    };
    float kneeFromThigh[3], kneeFromCalf[3], ankleFromCalf[3];
    apply(43, -0.38f, 0.f, 1.62f, kneeFromThigh);
    apply(42, -0.38f, 0.f, 1.62f, kneeFromCalf);
    apply(42, -0.38f, 0.f, 0.30f, ankleFromCalf);
    // Knee seam must match exactly across thigh and calf, pointing forward (+Y) at hip height (1.80 ft)!
    CHECK(near(kneeFromThigh[0], kneeFromCalf[0]) && near(kneeFromThigh[1], kneeFromCalf[1]) && near(kneeFromThigh[2], kneeFromCalf[2]));
    CHECK(near(kneeFromThigh[1], 1.33f, 0.02f) && near(kneeFromThigh[2], 1.80f, 0.02f));
    // Calf drops vertically straight down from knee to ankle at z = 0.48 ft.
    CHECK(near(ankleFromCalf[1], 1.33f, 0.02f) && near(ankleFromCalf[2], 0.48f, 0.02f));
}

TEST(canonical_fk_pose_morphology_preserves_wings_scales_tiny_and_clamps_crawler)
{
    constexpr uint32_t B = draw::Actors::kCanonicalBoneCount;
    float standBones[B * 12u] = {};
    float standPivots[B * 3u] = {};
    float deltas[B * 12u] = {};
    float out[B * 12u] = {};

    for (uint32_t b = 0; b < B; ++b) {
        standBones[b * 12u + 0] = 1.f; standBones[b * 12u + 5] = 1.f; standBones[b * 12u + 10] = 1.f;
        deltas[b * 12u + 0] = 1.f; deltas[b * 12u + 5] = 1.f; deltas[b * 12u + 10] = 1.f;
        standPivots[b * 3u + 2] = 2.5f;
    }
    // Strong left/right arm_p0 swings + kneel drop (-1.30 ft).
    deltas[0 * 12 + 11] = -1.30f;
    deltas[25 * 12 + 5] = 0.5f; deltas[25 * 12 + 6] = 0.866f;
    deltas[25 * 12 + 9] = -0.866f; deltas[25 * 12 + 10] = 0.5f;
    deltas[28 * 12 + 5] = 0.5f; deltas[28 * 12 + 6] = 0.866f;
    deltas[28 * 12 + 9] = -0.866f; deltas[28 * 12 + 10] = 0.5f;
    // Slight root yaw to verify tail counterbalance.
    deltas[0 * 12 + 0] = std::cos(0.2f); deltas[0 * 12 + 1] = -std::sin(0.2f);
    deltas[0 * 12 + 4] = std::sin(0.2f); deltas[0 * 12 + 5] = std::cos(0.2f);

    // 1. Flycanthrope-like winged + 6-segment tailed upright biped: wing pair (29..34) must stay at chest transform (no arm_p0 flail!).
    draw::Actors::MorphologyInfo fly;
    fly.armPairs = 2u; fly.legPairs = 1u; fly.hasWings = true; fly.tailCount = 6u;
    fly.hipHeight = 2.6f; fly.torsoThick = 0.7f; fly.backUpRad = 1.48f;
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, fly, out);
    for (uint32_t wingSlot = 29u; wingSlot <= 34u; ++wingSlot) {
        for (uint32_t k = 0; k < 12u; ++k)
            CHECK(near(out[wingSlot * 12u + k], out[0u * 12u + k], 1e-4f));
    }
    for (uint32_t t = 17u; t <= 22u; ++t) {
        for (uint32_t k = 0; k < 12u; ++k)
            CHECK(std::isfinite(out[t * 12u + k]));
    }

    // 2. Chudlet-like tiny neckless biped (hipHeight = 1.15, torsoBack = 1, neckCount = 0).
    draw::Actors::MorphologyInfo chud;
    chud.armPairs = 1u; chud.legPairs = 1u; chud.torsoBack = 1u; chud.torsoWaist = 1u; chud.neckCount = 0u;
    chud.hipHeight = 1.15f; chud.torsoThick = 0.45f; chud.backUpRad = 1.48f;
    standPivots[0 * 3 + 2] = 1.15f;
    standPivots[7 * 3 + 2] = 2.0f;
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, chud, out);
    // Pelvis z shift scaled by ~1.15/2.86 = 0.402 -> -0.523 ft (strictly above floor!).
    CHECK(out[2 * 12 + 11] > -0.95f && out[2 * 12 + 11] < -0.35f);

    // 3. unholy nightmare-like 6-legged winged shelled crawler (torsoBack = 0, hipHeight = 0.85, backUpRad = 0, tailCount = 4).
    draw::Actors::MorphologyInfo horror;
    horror.armPairs = 3u; horror.legPairs = 3u; horror.hasWings = true; horror.shelled = true;
    horror.torsoBack = 0u; horror.torsoWaist = 0u; horror.neckCount = 0u; horror.tailCount = 4u;
    horror.hipHeight = 0.85f; horror.torsoThick = 1.0f; horror.backUpRad = 0.f;
    standPivots[0 * 3 + 2] = 0.85f;
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, horror, out);
    // Wing pair (slots 35..40) untouched by arm_p0 swings!
    for (uint32_t wingSlot = 35u; wingSlot <= 40u; ++wingSlot) {
        for (uint32_t k = 0; k < 12u; ++k)
            CHECK(near(out[wingSlot * 12u + k], out[0u * 12u + k], 1e-4f));
    }
    // Pelvis never drops below floor clearance (maxDrop = max(0, 0.85 - 0.50) = 0.35 ft).
    CHECK(out[2 * 12 + 11] >= -0.351f);
}

TEST(canonical_fk_pose_skips_neck_when_neckless_and_pivots_at_base_for_multineck)
{
    constexpr uint32_t B = draw::Actors::kCanonicalBoneCount;
    float standBones[B * 12u] = {};
    float standPivots[B * 3u] = {};
    float deltas[B * 12u] = {};
    float out[B * 12u] = {};

    for (uint32_t b = 0; b < B; ++b) {
        standBones[b * 12u + 0] = 1.f; standBones[b * 12u + 5] = 1.f; standBones[b * 12u + 10] = 1.f;
        deltas[b * 12u + 0] = 1.f; deltas[b * 12u + 5] = 1.f; deltas[b * 12u + 10] = 1.f;
        standPivots[b * 3u + 2] = 3.0f;
    }
    standPivots[7 * 3 + 2] = 5.2f; // head
    standPivots[8 * 3 + 2] = 4.9f; // top of 2-joint neck
    standPivots[9 * 3 + 2] = 4.2f; // base of 2-joint neck (foot_of_neck)

    // Apply 30-deg X rotation on neck slot 8.
    const float a = 30.f * 3.14159265f / 180.f;
    deltas[8 * 12 + 5] = std::cos(a); deltas[8 * 12 + 6] = -std::sin(a);
    deltas[8 * 12 + 9] = std::sin(a); deltas[8 * 12 + 10] = std::cos(a);

    // 1. Neckless body (neckCount = 0): neck delta must NOT stack onto head slot 7.
    draw::Actors::MorphologyInfo neckless;
    neckless.neckCount = 0u;
    neckless.hipHeight = 2.86f;
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, neckless, out);
    CHECK(near(out[7 * 12 + 5], 1.f, 1e-4f));
    CHECK(near(out[7 * 12 + 6], 0.f, 1e-4f));
    CHECK(near(out[7 * 12 + 9], 0.f, 1e-4f));
    CHECK(near(out[7 * 12 + 10], 1.f, 1e-4f));

    // 2. Two-joint neck (neckCount = 2): neck rotates about base pivot standPivots[7 + 2] (slot 9, z = 4.2).
    draw::Actors::MorphologyInfo twoNeck;
    twoNeck.neckCount = 2u;
    twoNeck.hipHeight = 2.86f;
    draw::Actors::composeCanonicalFkPose(deltas, standBones, standPivots, twoNeck, out);
    const float* m = out + 7 * 12u;
    const float baseY = m[4] * 0.f + m[5] * 0.f + m[6] * 4.2f + m[7];
    const float baseZ = m[8] * 0.f + m[9] * 0.f + m[10] * 4.2f + m[11];
    CHECK(near(baseY, 0.f, 1e-4f));
    CHECK(near(baseZ, 4.2f, 1e-4f));
    CHECK(near(out[7 * 12 + 5], std::cos(a), 1e-4f));
    CHECK(near(out[7 * 12 + 9], std::sin(a), 1e-4f));
}
