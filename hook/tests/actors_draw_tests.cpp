// SPDX-License-Identifier: MIT
// Headless unit tests for GL 3.2 Core skeletal actor renderer (.osmm v2, .osma, .3dsN, outfits, DNA4, LOD, LRU, shaders, submit, Parts runtimeHidden).
#include "check.h"
#include "draw/actors.h"
#include "draw/body.h"
#include "draw/npc_hud.h"
#include "draw/parts.h"
#include "mods/packs.h"

#include <QBuffer>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QSet>
#include <QString>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QVector>
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif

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

    // Helmet & suit texture resolution for all 8 skin types + family-to-skinType mapping.
    CHECK(draw::body::skinTypeOfFamily(0) == 2);
    CHECK(draw::body::skinTypeOfFamily(1) == 0);
    CHECK(draw::body::skinTypeOfFamily(2) == 1);
    CHECK(draw::body::skinTypeOfFamily(3) == 4);
    for (int i = 0; i < 8; ++i) {
        CHECK(draw::Actors::helmetTexFileForSkin(i) == QStringLiteral("Vac%1Helmet.png").arg(i));
        CHECK(draw::Actors::helmetTexFileForSkin(i, OSM_OUTFIT_VACSUIT) == QStringLiteral("Vac%1Helmet.png").arg(i));
        CHECK(draw::Actors::helmetTexFileForSkin(i, OSM_OUTFIT_ARMOR) == QStringLiteral("PA%1Helmet0.png").arg(i));
    }
    CHECK(draw::Actors::helmetTexFileForSkin(-3, OSM_OUTFIT_VACSUIT) == QStringLiteral("Vac0Helmet.png"));
    CHECK(draw::Actors::helmetTexFileForSkin(12, OSM_OUTFIT_ARMOR) == QStringLiteral("PA7Helmet0.png"));
    CHECK(draw::Actors::suitBaseTexFile(OSM_OUTFIT_VACSUIT) == QStringLiteral("VacSuit.png"));
    CHECK(draw::Actors::suitBaseTexFile(OSM_OUTFIT_ARMOR) == QStringLiteral("PAMetal.png"));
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

    // Custom .osmm v2 rig: named joint resolution maps "head" (clip j=0, tx=42) to rig bone 3, "root" (clip j=1, tx=43) to rig bone 0.
    // With parent hierarchy (-1, 0, 1, 2) and identity invBind, world(head) = root * spine * neck * head -> tx = 43 + 42 = 85.
    // Test "anim_" stripping via anim_idle.osma matching rig clip name "idle".
    OsmArchetypeDesc botDesc = {};
    std::memcpy(botDesc.custom_pack_id, "npcpack", 7);
    std::memcpy(botDesc.custom_rig_file, "bot.osmm", 8);
    const OsmArchetype bot = actors.archetypeFromSpecies(QStringLiteral("m"), &botDesc);
    CHECK(bot != 0);
    const OsmClip botIdleClip = actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("anim_idle.osma"));
    CHECK(botIdleClip >= draw::Actors::kFirstCustomClipHandle);
    QVector<float> botPose;
    uint32_t botB = 0, botC = 0, botF = 0, botV = 0;
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), bot, &botPose, &botB, &botC, &botF, &botV));
    CHECK(botB == 4u);
    CHECK(botC == 2u); // 1 clip row + 1 trailing restPoseRow
    const size_t headTxOff = (size_t(0u) * size_t(botB * 3u) + 3u * 3u) * 4u + 3u;
    const size_t rootTxOff = (size_t(0u) * size_t(botB * 3u) + 0u * 3u) * 4u + 3u;
    CHECK(near(botPose[int(headTxOff)], 85.f));
    CHECK(near(botPose[int(rootTxOff)], 43.f));

    // Canonical clip 0 on a custom rig resolves to restPoseRow (rest tx = 0, tz = 0+1+2+3 = 6), NOT clip row 0.
    CHECK(actors.resolveClipRow(QStringLiteral("m"), bot, 0u) == 1u);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), bot, botIdleClip) == 0u);

    // Test cacheHandBoneTransformLocked clip_a / clip_b sampling.
    OsmActorInstance handInst = {};
    handInst.actor_id = 55;
    handInst.archetype = bot;
    handInst.xform[0] = 1.f; handInst.xform[5] = 1.f; handInst.xform[10] = 1.f;
    handInst.clip_a = botIdleClip;
    handInst.clip_b = botIdleClip;
    handInst.phase_a = 0.f;
    handInst.phase_b = 0.f;
    handInst.blend = 0.5f;
    handInst.light[3] = -1.f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 33, &handInst, sizeof handInst, 1u) == 1u);
    const double idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.renderShip(33, nullptr, idMat, idMat);
    float handMat[16] = {};
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 33, 55, handMat));
    CHECK(near(handMat[12], 85.f));

    // Add a second named clip on the custom rig to verify midpoint blend (85 and 21 -> 53).
    const QByteArray botWalk = buildOsmaV1(24.f, 2, 1, 1, "OSMA", false, "head", "root", 10.f);
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("walk.osma"), botWalk));
    CHECK(packs.registerPack(QStringLiteral("npcpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));
    const OsmClip botWalkClip = actors.clipLoad(QStringLiteral("m"), QStringLiteral("npcpack"), QStringLiteral("walk.osma"));
    CHECK(botWalkClip >= draw::Actors::kFirstCustomClipHandle);
    handInst.actor_id = 56;
    handInst.clip_a = botIdleClip; // head world tx = 43 + 42 = 85
    handInst.clip_b = botWalkClip; // head world tx = 11 + 10 = 21
    handInst.blend = 0.5f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 33, &handInst, sizeof handInst, 1u) == 1u);
    actors.renderShip(33, nullptr, idMat, idMat);
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 33, 56, handMat));
    CHECK(near(handMat[12], 53.f));

    // Verify canonical clip 0u puts the custom rig in rest pose (tx = 0, tz = 6).
    handInst.actor_id = 57;
    handInst.clip_a = 0u;
    handInst.clip_b = 0u;
    handInst.blend = 0.f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 33, &handInst, sizeof handInst, 1u) == 1u);
    actors.renderShip(33, nullptr, idMat, idMat);
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 33, 57, handMat));
    CHECK(near(handMat[12], 0.f) && near(handMat[14], 6.f));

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

TEST(body_stand_morphology_build_coarser_and_far_figure)
{
    constexpr uint32_t B = draw::body::kBones;
    float orgBones[B * 12u] = {};
    float orgPivots[B * 3u] = {};
    float suitBones[B * 12u] = {};
    float suitPivots[B * 3u] = {};
    draw::body::stand(false, orgBones, orgPivots);
    draw::body::stand(true, suitBones, suitPivots);

    // Every bone matrix is finite and suit shifts Z translations and pivot Z by +0.1094211 ft.
    for (uint32_t b = 0; b < B; ++b) {
        const float* om = orgBones + b * 12u;
        const float* sm = suitBones + b * 12u;
        for (int k = 0; k < 12; ++k) {
            CHECK(std::isfinite(om[k]) && std::isfinite(sm[k]));
            if (k == 11)
                CHECK(near(sm[k] - om[k], 0.1094211f, 1e-5f));
            else
                CHECK(near(sm[k], om[k], 1e-5f));
        }
        CHECK(near(suitPivots[b * 3u + 0], orgPivots[b * 3u + 0], 1e-5f));
        CHECK(near(suitPivots[b * 3u + 1], orgPivots[b * 3u + 1], 1e-5f));
        CHECK(near(suitPivots[b * 3u + 2] - orgPivots[b * 3u + 2], 0.1094211f, 1e-5f));
    }

    const auto orgMorph = draw::body::morphology(false);
    const auto suitMorph = draw::body::morphology(true);
    CHECK(orgMorph.armPairs == 1u && orgMorph.legPairs == 1u && orgMorph.neckCount == 1u);
    CHECK(near(orgMorph.hipHeight, 2.9572875f, 1e-4f));
    CHECK(near(suitMorph.hipHeight, 3.0667086f, 1e-4f));

    // Synthetic weighted 3dsN build -> valid Figure, coarser reduces tris, farFigure builds valid box figure.
    auto makePiece = [](const char* grpName) -> draw::Mesh3dsData {
        QByteArray verts;
        appendU16(verts, 3u);
        const float pts[9] = {0.f, 0.f, 0.f, 0.8f, 0.f, 0.f, 0.f, 0.8f, 0.4f};
        for (float p : pts) appendF32(verts, p);
        QByteArray uvs;
        appendU16(uvs, 3u);
        const float uvData[6] = {0.05f, 0.8f, 0.2f, 0.8f, 0.05f, 0.95f};
        for (float u : uvData) appendF32(uvs, u);
        QByteArray faces;
        appendU16(faces, 1u);
        appendU16(faces, 0u); appendU16(faces, 1u); appendU16(faces, 2u); appendU16(faces, 0u);
        for (int i = 0; i < 3; ++i) { appendF32(faces, 0.f); appendF32(faces, 0.f); appendF32(faces, 1.f); }
        QByteArray gName(grpName, int(std::strlen(grpName)) + 1);
        QByteArray gPts;
        appendU16(gPts, 4u); // 3 weighted vertices + 1 trailing pivot point
        for (int i = 0; i < 3; ++i) {
            appendF32(gPts, pts[i * 3 + 0]); appendF32(gPts, pts[i * 3 + 1]); appendF32(gPts, pts[i * 3 + 2]);
            appendF32(gPts, 1.f);
        }
        appendF32(gPts, 0.f); appendF32(gPts, 0.f); appendF32(gPts, 0.f); appendF32(gPts, 0.f);
        const QByteArray grp = make3dsChunk(0x4112, make3dsChunk(0x4113, gName) + make3dsChunk(0x4114, gPts));
        const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4110, verts) + make3dsChunk(0x4140, uvs) +
                                                     make3dsChunk(0x4120, faces) + grp);
        QByteArray objBody("Piece", 6);
        objBody.append(mesh);
        draw::Mesh3dsData md;
        CHECK(draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md));
        return md;
    };
    draw::body::Pieces reader = [&](const QString& name, draw::Mesh3dsData* out) -> bool {
        if (name.contains(QStringLiteral("Skull")) || name.contains(QStringLiteral("Eye")) ||
            name.contains(QStringLiteral("Ear")) || name.contains(QStringLiteral("Nose")) ||
            name.contains(QStringLiteral("Mouth")) || name.contains(QStringLiteral("Crest")))
            *out = makePiece("Head");
        else if (name.contains(QStringLiteral("Neck")))
            *out = makePiece("Neck00");
        else if (name.contains(QStringLiteral("ArmLeft")))
            *out = makePiece("UpperArmLeft");
        else if (name.contains(QStringLiteral("ArmRight")))
            *out = makePiece("UpperArmRight");
        else if (name.contains(QStringLiteral("HandLeft")))
            *out = makePiece("HandLeft");
        else if (name.contains(QStringLiteral("HandRight")))
            *out = makePiece("HandRight");
        else if (name.contains(QStringLiteral("LegLeft")))
            *out = makePiece("ThighLeft");
        else if (name.contains(QStringLiteral("LegRight")))
            *out = makePiece("ThighRight");
        else if (name.contains(QStringLiteral("FootLeft")))
            *out = makePiece("FootLeft");
        else if (name.contains(QStringLiteral("FootRight")))
            *out = makePiece("FootRight");
        else
            *out = makePiece("Torso");
        return true;
    };
    draw::body::Figure orgFig;
    CHECK(draw::body::build(2, false, reader, &orgFig));
    const int orgVerts = orgFig.pos.size() / 3;
    CHECK(orgVerts > 0 && !orgFig.faces.isEmpty());
    for (int i = 0; i < orgVerts; ++i) {
        const float wsum = orgFig.weight[i * 4 + 0] + orgFig.weight[i * 4 + 1] +
                           orgFig.weight[i * 4 + 2] + orgFig.weight[i * 4 + 3];
        CHECK(near(wsum, 1.f, 1e-4f));
        CHECK(orgFig.slot[i] >= 1.f);
    }

    draw::body::Figure suitFig;
    CHECK(draw::body::build(2, true, reader, &suitFig));
    bool sawSuitMat = false, sawHelmetMat = false;
    for (float s : suitFig.slot) {
        if (near(s, 1.f)) sawSuitMat = true;
        if (near(s, 2.f)) sawHelmetMat = true;
    }
    CHECK(sawSuitMat && sawHelmetMat);

    draw::body::Figure farFig;
    draw::body::farFigure(orgFig, &farFig);
    CHECK(farFig.pos.size() >= 8 * 3 && farFig.faces.size() >= 36);
    draw::body::Figure midFig;
    draw::body::coarser(orgFig, 0.05f, &midFig);
    CHECK(!midFig.faces.isEmpty() && midFig.faces.size() <= orgFig.faces.size());
}

TEST(lane_m_bottom_row_first_png_front_face_and_oneshot_phase)
{
    // Top row RED (255,0,0,255), bottom row BLUE (0,0,255,255).
    QImage img(2, 4, QImage::Format_RGBA8888);
    img.fill(QColor(0, 255, 0, 255));
    for (int x = 0; x < 2; ++x) {
        img.setPixelColor(x, 0, QColor(255, 0, 0, 255));
        img.setPixelColor(x, 3, QColor(0, 0, 255, 255));
    }
    QByteArray png;
    QBuffer buf(&png);
    CHECK(buf.open(QIODevice::WriteOnly));
    CHECK(img.save(&buf, "PNG"));
    buf.close();

    QByteArray rgba;
    uint32_t w = 0, h = 0;
    const auto suitSpec = draw::Actors::resolveOutfit(OSM_OUTFIT_VACSUIT, 0);
    CHECK(draw::Actors::resolveAlbedoRgba(png, suitSpec, QStringLiteral("m"), QString(), QString(), nullptr, &rgba, &w, &h));
    CHECK(w == 2u && h == 4u && rgba.size() == 32);
    // OpenGL bottom-row-first: row 0 must be BLUE (QImage y=3), row 3 must be RED (QImage y=0).
    CHECK(uint8_t(rgba[0]) == 0u && uint8_t(rgba[1]) == 0u && uint8_t(rgba[2]) == 255u);
    const int row3 = 3 * 2 * 4;
    CHECK(uint8_t(rgba[row3 + 0]) == 255u && uint8_t(rgba[row3 + 1]) == 0u && uint8_t(rgba[row3 + 2]) == 0u);

    // Composite overlay onto top row: result is still bottom-row-first (row 0 stays BLUE, row 3 becomes GREEN).
    QImage ovImg(2, 4, QImage::Format_RGBA8888);
    ovImg.fill(QColor(0, 0, 0, 0));
    for (int x = 0; x < 2; ++x)
        ovImg.setPixelColor(x, 0, QColor(0, 255, 0, 255));
    QByteArray ovPng;
    QBuffer ovBuf(&ovPng);
    CHECK(ovBuf.open(QIODevice::WriteOnly));
    CHECK(ovImg.save(&ovBuf, "PNG"));
    ovBuf.close();
    QTemporaryDir ovTmp;
    CHECK(ovTmp.isValid());
    QHash<QString, QByteArray> ovFiles;
    CHECK(writePackFile(QDir(ovTmp.path()), ovFiles, QStringLiteral("ov.png"), ovPng));
    mods::Packs ovPacks;
    CHECK(ovPacks.registerPack(QStringLiteral("ovp"), QStringLiteral("npc"), QDir(ovTmp.path()), true, ovFiles));
    QByteArray comp;
    CHECK(draw::Actors::resolveAlbedoRgba(png, suitSpec, QStringLiteral("m"), QStringLiteral("ovp"),
                                          QStringLiteral("ov.png"), &ovPacks, &comp, &w, &h));
    CHECK(uint8_t(comp[0]) == 0u && uint8_t(comp[1]) == 0u && uint8_t(comp[2]) == 255u);
    CHECK(uint8_t(comp[row3 + 0]) == 0u && uint8_t(comp[row3 + 1]) == 255u && uint8_t(comp[row3 + 2]) == 0u);

    // FrontFace CW for organic/suit bodies, CCW for custom rigs & props, saved/restored in KeptGl.
    const QByteArray actorsCpp = check::file(QStringLiteral("hook/src/draw/actors.cpp"));
    CHECK(actorsCpp.contains("gl.FrontFace(rec.isCustomRig ? GL_CCW : GL_CW);"));
    CHECK(actorsCpp.contains("gl.FrontFace(GL_CCW);"));
    CHECK(actorsCpp.contains("GL_FRONT_FACE"));
    CHECK(actorsCpp.contains("GL_CULL_FACE_MODE"));

    // One-shot (loop == 0) clip holds last frame at phase >= 1.0 instead of wrapping to frame 0!
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QHash<QString, QByteArray> files;
    const char* rigNames[4] = {"root", "spine", "neck", "head"};
    const int16_t rigParents[4] = {-1, 0, 1, 2};
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("bot.osmm"),
                        buildOsmmV2(4, 2, rigParents, nullptr, 1.f, "OSMM", true, rigNames)));
    // 4 frames, loop = 0: frame 0 head local tx=0, frame 3 head local tx=30 (root local tx=31 -> world head tx=61).
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("open.osma"),
                        buildOsmaV1(24.f, 4, 0, 1, "OSMA", false, "head", "root", 0.f)));
    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("oneshotpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));
    draw::Actors actors;
    actors.setPacks(&packs);
    OsmArchetypeDesc d = {};
    std::memcpy(d.custom_pack_id, "oneshotpack", 11);
    std::memcpy(d.custom_rig_file, "bot.osmm", 8);
    const OsmArchetype bot = actors.archetypeFromSpecies(QStringLiteral("m"), &d);
    const OsmClip openClip = actors.clipLoad(QStringLiteral("m"), QStringLiteral("oneshotpack"), QStringLiteral("open.osma"));
    CHECK(bot != 0 && openClip >= draw::Actors::kFirstCustomClipHandle);
    OsmActorInstance inst = {};
    inst.actor_id = 901;
    inst.archetype = bot;
    inst.xform[0] = 1.f; inst.xform[5] = 1.f; inst.xform[10] = 1.f;
    inst.clip_a = openClip;
    inst.clip_b = openClip;
    inst.phase_a = 1.5f; // beyond end of one-shot -> must hold last frame (tx = 61), NOT wrap to 1!
    inst.phase_b = 1.5f;
    inst.light[3] = -1.f;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_SHIP, 5, &inst, sizeof inst, 1u) == 1u);
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.renderShip(5, nullptr, id, id);
    float hm[16] = {};
    CHECK(actors.handBoneTransform(OSM_FRAME_SHIP, 5, 901, hm));
    CHECK(near(hm[12], 61.f, 0.2f));
}

TEST(custom_rig_hierarchy_invbind_joint_mode_zero_and_outfit_tex)
{
    // Build a 3-bone rig: root (parent -1, restZ=1), mid (parent 0, restZ=2), hand_r (parent 1, restZ=3).
    // World rest positions: root = (0,0,1), mid = (0,0,3), hand_r = (0,0,6).
    // Set invBind translations to -(world rest) so world * invBind == identity at rest!
    QByteArray rig;
    rig.append("OSMM", 4);
    appendU32(rig, 2u);
    appendU32(rig, 4u); // verts
    appendU32(rig, 6u); // indices
    appendU32(rig, 3u); // joints
    appendU32(rig, 1u); // clips
    const float pos[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
    for (float f : pos) appendF32(rig, f);
    for (int i = 0; i < 4; ++i) { appendF32(rig, 0); appendF32(rig, 0); appendF32(rig, 1); }
    for (int i = 0; i < 4; ++i) { appendF32(rig, float(i & 1)); appendF32(rig, float((i >> 1) & 1)); }
    const uint32_t idx[6] = {0, 1, 2, 0, 1, 3};
    for (uint32_t u : idx) appendU32(rig, u);
    for (int i = 0; i < 4; ++i) { appendU8(rig, 2); appendU8(rig, 0); appendU8(rig, 0); appendU8(rig, 0); }
    for (int i = 0; i < 4; ++i) { appendU8(rig, 255); appendU8(rig, 0); appendU8(rig, 0); appendU8(rig, 0); }
    const char* names[3] = {"root", "mid", "hand_r"};
    const int16_t parents[3] = {-1, 0, 1};
    const float restZ[3] = {1.f, 2.f, 3.f};
    const float invZ[3] = {-1.f, -3.f, -6.f};
    for (int j = 0; j < 3; ++j) {
        appendFixedStr(rig, names[j], 32);
        appendI16(rig, parents[j]);
        appendI16(rig, 0);
        appendIdentity3x4(rig, 0.f, 0.f, invZ[j]);
        appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, restZ[j]);
        appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, 1.f);
        appendF32(rig, 1.f); appendF32(rig, 1.f); appendF32(rig, 1.f);
    }
    rig.append("idle", 4);
    appendU8(rig, 0);

    QImage texImg(2, 2, QImage::Format_RGBA8888);
    texImg.fill(QColor(80, 160, 240, 255));
    QByteArray texPng;
    QBuffer texBuf(&texPng);
    CHECK(texBuf.open(QIODevice::WriteOnly));
    CHECK(texImg.save(&texBuf, "PNG"));
    texBuf.close();

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QHash<QString, QByteArray> files;
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("droid.osmm"), rig));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("anim_idle.osma"),
                        buildOsmaV1(24.f, 4, 1, 0, "OSMA", false, "root", "head", 77.f)));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("skin_custom.png"), texPng));

    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("droidpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));

    draw::Actors actors;
    actors.setPacks(&packs);
    const OsmClip canonicalIdle = actors.clipLoad(QStringLiteral("m"), QStringLiteral("droidpack"), QStringLiteral("anim_idle.osma"));
    CHECK(canonicalIdle >= draw::Actors::kFirstCustomClipHandle);

    OsmArchetypeDesc desc = {};
    std::memcpy(desc.custom_pack_id, "droidpack", 9);
    std::memcpy(desc.custom_rig_file, "droid.osmm", 10);
    std::memcpy(desc.outfit_tex_file, "skin_custom.png", 15);
    const OsmArchetype arch = actors.archetypeFromSpecies(QStringLiteral("m"), &desc);
    CHECK(arch != 0);
    // joint_mode 0 clip must NOT bind onto custom rig: resolves to restPoseRow and stands at identity skin matrix.
    CHECK(actors.resolveClipRow(QStringLiteral("m"), arch, canonicalIdle) == 1u);
    QVector<float> pose;
    uint32_t bc = 0, cc = 0, fc = 0, ver = 0;
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), arch, &pose, &bc, &cc, &fc, &ver));
    CHECK(bc == 3u && cc == 2u);
    for (uint32_t b = 0; b < 3u; ++b) {
        const size_t off = (size_t(1u * fc) * size_t(bc * 3u) + size_t(b * 3u)) * 4u;
        CHECK(near(pose[int(off + 0)], 1.f) && near(pose[int(off + 3)], 0.f));
        CHECK(near(pose[int(off + 5)], 1.f) && near(pose[int(off + 7)], 0.f));
        CHECK(near(pose[int(off + 10)], 1.f) && near(pose[int(off + 11)], 0.f));
    }
    // Custom rig hand bone detected from "hand_r" (index 2).
    CHECK(actors.archetypeHandBone(QStringLiteral("m"), arch) == 2u);
}

TEST(r_to_h3_pack_scoping_frames_flags_lights_and_lru_evicted_state)
{
    QTemporaryDir tmpA, tmpB;
    CHECK(tmpA.isValid() && tmpB.isValid());
    QHash<QString, QByteArray> filesA, filesB;
    const char* rigNames[4] = {"root", "spine", "neck", "head"};
    const int16_t rigParents[4] = {-1, 0, 1, 2};
    const QByteArray rigBytes = buildOsmmV2(4, 2, rigParents, nullptr, 1.f, "OSMM", true, rigNames);
    CHECK(writePackFile(QDir(tmpA.path()), filesA, QStringLiteral("rig.osmm"), rigBytes));
    CHECK(writePackFile(QDir(tmpA.path()), filesA, QStringLiteral("idle.osma"),
                        buildOsmaV1(24.f, 4, 1, 1, "OSMA", false, "head", "root", 10.f)));
    CHECK(writePackFile(QDir(tmpB.path()), filesB, QStringLiteral("rig.osmm"), rigBytes));
    // 60 frames (> 16!) to verify r-to-h3 #3 high frame count support.
    CHECK(writePackFile(QDir(tmpB.path()), filesB, QStringLiteral("idle.osma"),
                        buildOsmaV1(24.f, 60, 1, 1, "OSMA", false, "head", "root", 50.f)));

    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("packA"), QStringLiteral("npc"), QDir(tmpA.path()), true, filesA));
    CHECK(packs.registerPack(QStringLiteral("packB"), QStringLiteral("npc"), QDir(tmpB.path()), true, filesB));

    draw::Actors actors;
    actors.setPacks(&packs);
    OsmArchetypeDesc dA = {}, dB = {};
    std::memcpy(dA.custom_pack_id, "packA", 5);
    std::memcpy(dA.custom_rig_file, "rig.osmm", 8);
    std::memcpy(dB.custom_pack_id, "packB", 5);
    std::memcpy(dB.custom_rig_file, "rig.osmm", 8);
    const OsmArchetype archA = actors.archetypeFromSpecies(QStringLiteral("m"), &dA);
    const OsmArchetype archB = actors.archetypeFromSpecies(QStringLiteral("m"), &dB);
    CHECK(archA != 0 && archB != 0);

    const OsmClip clipA = actors.clipLoad(QStringLiteral("m"), QStringLiteral("packA"), QStringLiteral("idle.osma"));
    QVector<float> pA, pB;
    uint32_t bc = 0, cc = 0, fc = 0, verA1 = 0, verA2 = 0, verB1 = 0, verB2 = 0;
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), archA, &pA, &bc, &cc, &fc, &verA1));
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), archB, &pB, &bc, &cc, &fc, &verB1));

    // Loading packB's clip must re-bake ONLY archB, NOT archA (handover-r.md:31 & r-to-h3 #1).
    const OsmClip clipB = actors.clipLoad(QStringLiteral("m"), QStringLiteral("packB"), QStringLiteral("idle.osma"));
    CHECK(clipA >= draw::Actors::kFirstCustomClipHandle && clipB >= draw::Actors::kFirstCustomClipHandle);
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), archA, &pA, &bc, &cc, &fc, &verA2));
    CHECK(verA2 == verA1);
    CHECK(actors.archetypePoseSnapshot(QStringLiteral("m"), archB, &pB, &bc, &cc, &fc, &verB2));
    CHECK(verB2 > verB1);
    CHECK(fc == 60u); // 60 frames baked directly (not squeezed to 16)!

    // Pack A's clip handle is unknown on Pack B's rig -> resolves to restPoseRow (r-to-h3 #2).
    CHECK(actors.resolveClipRow(QStringLiteral("m"), archA, clipA) == 0u);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), archA, clipB) == 1u);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), archB, clipB) == 0u);
    CHECK(actors.resolveClipRow(QStringLiteral("m"), archB, clipA) == 1u);

    // Shader & code checks for OSM_ACTOR_TWO_SIDED, OSM_ACTOR_GLOW, custom rig ship fade, and ship dynamic lights.
    const char* fs = draw::Actors::fragmentShaderSource();
    CHECK(containsStr(fs, "u_lightCount"));
    CHECK(containsStr(fs, "u_lightPos"));
    CHECK(containsStr(fs, "u_lightColor"));
    const QByteArray actorsCpp = check::file(QStringLiteral("hook/src/draw/actors.cpp"));
    CHECK(actorsCpp.contains("OSM_ACTOR_TWO_SIDED"));
    CHECK(actorsCpp.contains("OSM_ACTOR_GLOW"));
    CHECK(actorsCpp.contains("rec.isCustomRig && isShip"));

    // LRU eviction of a live archetype marks archetypeReady == 2 (r-to-h3 #8).
    QImage bigTex(1024, 1024, QImage::Format_RGBA8888);
    bigTex.fill(QColor(40, 80, 120, 255));
    QByteArray bigPng;
    QBuffer bigBuf(&bigPng);
    CHECK(bigBuf.open(QIODevice::WriteOnly));
    CHECK(bigTex.save(&bigBuf, "PNG"));
    bigBuf.close();
    QHash<QString, QByteArray> evFiles = filesA;
    CHECK(writePackFile(QDir(tmpA.path()), evFiles, QStringLiteral("big4mb.png"), bigPng));
    mods::Packs evPacks;
    CHECK(evPacks.registerPack(QStringLiteral("evpack"), QStringLiteral("npc"), QDir(tmpA.path()), true, evFiles));
    draw::Actors evActors;
    evActors.setPacks(&evPacks);
    OsmArchetypeDesc evDesc = {};
    std::memcpy(evDesc.custom_pack_id, "evpack", 6);
    std::memcpy(evDesc.custom_rig_file, "rig.osmm", 8);
    std::memcpy(evDesc.outfit_tex_file, "big4mb.png", 10);
    QVector<OsmArchetype> evList;
    for (int i = 0; i < 28; ++i) { // 28 * ~4 MB > 96 MB LRU cap
        const OsmArchetype h = evActors.archetypeFromSpecies(QStringLiteral("ev"), &evDesc);
        CHECK(h != 0);
        evList.append(h);
    }
    CHECK(evActors.archetypeReady(QStringLiteral("ev"), evList.first()) == 2u);
    CHECK(evActors.archetypeReady(QStringLiteral("ev"), evList.last()) == 1u);
}

TEST(h3_clearing_submit_nearest_cap_building_matrix_shadow_world_light_and_async)
{
    draw::Actors actors;
    OsmArchetypeDesc d = {};
    std::memcpy(d.species_key, "human", 5);
    const OsmArchetype a1 = actors.archetypeFromSpecies(QStringLiteral("m1"), &d);
    const OsmArchetype a2 = actors.archetypeFromSpecies(QStringLiteral("m2"), &d);
    CHECK(a1 != 0 && a2 != 0);

    // Clearing submit (count == 0 or null data) removes only that mod's batch in that frame, leaving m2 intact.
    OsmActorInstance i1 = {}, i2 = {};
    i1.actor_id = 1; i1.archetype = a1; i1.xform[0] = 1.f; i1.xform[5] = 1.f; i1.xform[10] = 1.f; i1.light[3] = -1.f;
    i2.actor_id = 2; i2.archetype = a2; i2.xform[0] = 1.f; i2.xform[5] = 1.f; i2.xform[10] = 1.f; i2.light[3] = -1.f;
    CHECK(actors.submit(QStringLiteral("m1"), OSM_FRAME_SHIP, 10, &i1, sizeof i1, 1u) == 1u);
    CHECK(actors.submit(QStringLiteral("m2"), OSM_FRAME_SHIP, 10, &i2, sizeof i2, 1u) == 1u);
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 10) == 2u);
    CHECK(actors.submit(QStringLiteral("m1"), OSM_FRAME_SHIP, 10, nullptr, sizeof i1, 0u) == 0u);
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 10) == 1u);
    CHECK(actors.submit(QStringLiteral("m2"), OSM_FRAME_SHIP, 10, &i2, sizeof i2, 0u) == 0u);
    CHECK(actors.queuedCount(OSM_FRAME_SHIP, 10) == 0u);
    CHECK(actors.drawnLast(OSM_FRAME_SHIP, 10) == 0u);

    // Nearest-to-eye kept at cap 4096 when a reference eye is recorded.
    const double camAt100[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -100, 0, 0, 1};
    const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    actors.renderShip(42, nullptr, camAt100, id); // records eye=(100, 0, 0) for ship 42
    QVector<OsmActorInstance> crowd(4100, i1);
    for (int i = 0; i < crowd.size(); ++i) {
        crowd[i].actor_id = uint32_t(i + 1);
        crowd[i].xform[3] = (i == 4099) ? 100.f : float(5000 + i);
    }
    QVector<draw::Actors::AcceptedAnchor> accepted;
    CHECK(actors.submit(QStringLiteral("m1"), OSM_FRAME_SHIP, 42, crowd.constData(), sizeof(OsmActorInstance),
                        uint32_t(crowd.size()), &accepted) == draw::Actors::kMaxInstancesPerFrame);
    bool keptClosest = false;
    for (const auto& an : accepted) {
        if (an.actorId == 4100u)
            keptClosest = true;
    }
    CHECK(keptClosest);

    // setFrameAtom + resolveBuildingModelMatrixForTest resolves building matrices by building handle -> atomId.
    static double s_idMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static double s_bdMat[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 11, 22, 33, 1};
    auto bdLookup = [](const void*, const void* idPtr) -> const double* {
        uint32_t atomId = 0;
        std::memcpy(&atomId, idPtr, 4);
        return (atomId == 555u) ? s_bdMat : s_idMat;
    };
    auto bdId = []() -> const double* { return s_idMat; };
    int dummyWorld = 0, dummyMatrices = 0;
    actors.setMatrixHooksForTest(bdLookup, bdId, 0);
    actors.setFrameContext(&dummyWorld, &dummyMatrices);
    actors.setFrameAtom(OSM_FRAME_BUILDING, 77u, 555u);
    double outBd[16] = {};
    CHECK(actors.resolveBuildingModelMatrixForTest(77u, outBd));
    CHECK(near(float(outBd[12]), 11.f) && near(float(outBd[13]), 22.f) && near(float(outBd[14]), 33.f));
    actors.setFrameAtom(OSM_FRAME_BUILDING, 77u, 0u);
    CHECK(!actors.resolveBuildingModelMatrixForTest(77u, outBd));

    // World light clamping + up-relative sun in actor and prop shaders.
    actors.setWorldLight(0.15f);
    actors.setWorldLight(std::numeric_limits<float>::quiet_NaN());
    CHECK(containsStr(draw::Actors::vertexShaderSource(), "v_sunDir"));
    CHECK(containsStr(draw::Actors::propVertexShaderSource(), "v_sunDir"));

    // Shadow pass skips non-Plants families and Low variant safely.
    struct FakeFit { double m[16]; } fit;
    std::copy_n(id, 16, fit.m);
    struct FakeShadowPass { const void* fit; int cascade; int family; int variant; };
    FakeShadowPass terrainPass{&fit, 0, 1, 0};
    FakeShadowPass lowPlantsPass{&fit, 0, 3, 4};
    FakeShadowPass plantsPass{&fit, 0, 3, 0};
    actors.renderShadowDepth(&dummyWorld, &terrainPass, &dummyMatrices);
    actors.renderShadowDepth(&dummyWorld, &lowPlantsPass, &dummyMatrices);
    actors.renderShadowDepth(&dummyWorld, &plantsPass, &dummyMatrices);

    // Async worker thread build path: returns handle, finishes to readyState == 1, and stopMod while building is safe.
    draw::Actors asyncActors;
    asyncActors.setAsyncBuildForTest(true);
    const OsmArchetype asyncArch = asyncActors.archetypeFromSpecies(QStringLiteral("amod"), &d);
    CHECK(asyncArch != 0);
    asyncActors.waitForBuildsForTest();
    CHECK(asyncActors.archetypeReady(QStringLiteral("amod"), asyncArch) == 1u);
    const OsmArchetype cancelledArch = asyncActors.archetypeFromSpecies(QStringLiteral("cmod"), &d);
    CHECK(cancelledArch != 0);
    asyncActors.stopMod(QStringLiteral("cmod"));
    asyncActors.waitForBuildsForTest();
    CHECK(asyncActors.archetypeReady(QStringLiteral("cmod"), cancelledArch) == 0u);
}

TEST(parts_begin_draw_kept_queue_and_prop_textures)
{
    draw::Parts parts;
    const uint8_t rgba[16] = {
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 0, 255,
    };
    const OsmMesh meshA = parts.meshCreateFromOsmm(QStringLiteral("mA"), buildOsmmV1(), QString(), rgba, 2u, 2u, 0.35f, true);
    const OsmMesh meshB = parts.meshCreateFromOsmm(QStringLiteral("mB"), buildOsmmV1());
    CHECK(meshA != 0 && meshB != 0);

    // copyMeshTextureForMod enforces mod isolation and returns texture, emissive, doubleSided.
    QByteArray outRgba;
    uint32_t outW = 0, outH = 0;
    float outEm = 0.f;
    bool outDs = false;
    CHECK(parts.copyMeshTextureForMod(QStringLiteral("mA"), meshA, &outRgba, &outW, &outH, &outEm, &outDs));
    CHECK(outW == 2u && outH == 2u && outRgba.size() == 16);
    CHECK(uint8_t(outRgba[0]) == 255u && uint8_t(outRgba[15]) == 255u);
    CHECK(near(outEm, 0.35f) && outDs);
    CHECK(!parts.copyMeshTextureForMod(QStringLiteral("mB"), meshA, &outRgba, &outW, &outH));
    CHECK(!parts.copyMeshTextureForMod(QStringLiteral("mB"), meshB, &outRgba, &outW, &outH));

    // beginDraw drops only that mod's queued draws on that ship; renderQueued does not erase the queue.
    const float idF[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const double idD[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float amb[3] = {0.3f, 0.3f, 0.3f};
    parts.drawMesh(QStringLiteral("mA"), 10, meshA, idF, 0xffffffffu, 0.f);
    parts.drawMesh(QStringLiteral("mB"), 10, meshB, idF, 0xffffffffu, 0.f);
    parts.drawMesh(QStringLiteral("mA"), 20, meshA, idF, 0xffffffffu, 0.f);
    parts.renderQueued(10, idD, amb, nullptr, 0u);
    CHECK(parts.hasQueuedDraws(10)); // queue kept across render passes!
    parts.beginDraw(QStringLiteral("mA"), 10);
    CHECK(parts.hasQueuedDraws(10));
    CHECK(parts.hasQueuedDraws(20));
    const QVector<draw::QueuedMeshDraw> ship10 = parts.takeDrawQueue(10);
    CHECK(ship10.size() == 1 && ship10[0].modId == QStringLiteral("mB"));
    const QVector<draw::QueuedMeshDraw> ship20 = parts.takeDrawQueue(20);
    CHECK(ship20.size() == 1 && ship20[0].modId == QStringLiteral("mA"));

    // Prop shaders sample texture + emissive.
    CHECK(containsStr(draw::Actors::propVertexShaderSource(), "a_uv"));
    CHECK(containsStr(draw::Actors::propFragmentShaderSource(), "u_hasTex"));
    CHECK(containsStr(draw::Actors::propFragmentShaderSource(), "u_tex"));
    CHECK(containsStr(draw::Actors::propFragmentShaderSource(), "u_emissive"));
}

TEST(npc_hud_frame_filtering_and_keep_anchors)
{
    CHECK(draw::NpcHud::showsInFrame(QString(), QStringLiteral("ship:1")));
    CHECK(draw::NpcHud::showsInFrame(QStringLiteral("ship:1"), QString()));
    CHECK(draw::NpcHud::showsInFrame(QStringLiteral("ship:1"), QStringLiteral("ship:1")));
    CHECK(!draw::NpcHud::showsInFrame(QStringLiteral("ship:1"), QStringLiteral("ship:2")));

    draw::NpcHud hud;
    double now = 10.0;
    hud.setClock([&]() { return now; });
    const float p1[3] = {1.f, 2.f, 3.f};
    const float p2[3] = {4.f, 5.f, 6.f};
    hud.setActorAnchorForMod(QStringLiteral("m1"), 101u, p1, QStringLiteral("ship:1"));
    hud.setActorAnchorForMod(QStringLiteral("m1"), 102u, p2, QStringLiteral("ship:1"));
    hud.setActorAnchorForMod(QStringLiteral("m1"), 103u, p2, QStringLiteral("world:0"));
    hud.setActorAnchorForMod(QStringLiteral("m2"), 201u, p1, QStringLiteral("ship:1"));
    CHECK(hud.speechBubble(QStringLiteral("m1"), 101u, QStringLiteral("keep"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("m1"), 102u, QStringLiteral("drop"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("m1"), 103u, QStringLiteral("other frame"), 5.f, 0u) != 0u);
    CHECK(hud.speechBubble(QStringLiteral("m2"), 201u, QStringLiteral("other mod"), 5.f, 0u) != 0u);
    hud.setPrompt(QStringLiteral("m1"), 102u, QStringLiteral("E"), QStringLiteral("Talk"));
    CHECK(hud.activePromptActor() == 102u);

    // Keep only actor 101 in ship:1 for m1 -> drops 102's bubble and prompt, preserves 101, 103, and m2's 201.
    hud.keepAnchorsForMod(QStringLiteral("m1"), QStringLiteral("ship:1"), QSet<uint32_t>{101u});
    CHECK(!hud.hasActivePrompt());
    const auto live = hud.liveBubbles(now);
    CHECK(live.size() == 3);
    for (const auto& b : live)
        CHECK(!(b.modId == QStringLiteral("m1") && b.actorId == 102u));
}

TEST(dhdna_decode_roundtrip_and_nonhuman_flycanthrope_body)
{
    // Exact 24-byte vector for DhDNA::InitDefaultHuman (matches drydock-public preview/character.rs:346).
    const uint8_t human24[draw::body::kDnaBytes] = {
        0x65, 0x0d, 0x80, 0x92, 0x80, 0x10, 0x71, 0x16, 0x82, 0x77, 0x58, 0x6a,
        0x54, 0x46, 0x05, 0x82, 0xa2, 0x54, 0xc2, 0x72, 0x56, 0x14, 0x14, 0x00,
    };
    draw::body::DhDna h;
    CHECK(draw::body::DhDna::fromBytes(human24, sizeof human24, &h));
    const draw::body::DhDna def = draw::body::DhDna::defaultHuman(2);
    CHECK(h.SkinType == def.SkinType && h.OverallSize == def.OverallSize);
    CHECK(h.ArmPairs == def.ArmPairs && h.LegPairs == def.LegPairs && h.TorsoVertebrae == def.TorsoVertebrae);
    CHECK(h.TopSkinSubtype == def.TopSkinSubtype && h.BottomSkinSubtype == def.BottomSkinSubtype);
    CHECK(h.EarType == def.EarType && h.EyeType == def.EyeType && h.NoseType == def.NoseType && h.MouthType == def.MouthType);
    CHECK(h.HeadCrestSize == def.HeadCrestSize && h.TailType == def.TailType && h.TailVertebrae == def.TailVertebrae);
    CHECK(h.WingSubType == def.WingSubType && h.skinFamily() == 0);
    uint8_t roundTrip[draw::body::kDnaBytes] = {};
    h.encodeBytes(roundTrip);
    CHECK(std::memcmp(roundTrip, human24, draw::body::kDnaBytes) == 0);

    // .chr-wrapped buffer accepted; all-zero and truncated rejected.
    QByteArray chrWrap;
    chrWrap.append(char(0x11)); chrWrap.append(char(0x01));
    chrWrap.append(char(0)); chrWrap.append(char(0)); chrWrap.append(char(0)); chrWrap.append(char(24));
    chrWrap.append(reinterpret_cast<const char*>(human24), int(sizeof human24));
    chrWrap.append(char(1)); chrWrap.append(char(0));
    draw::body::DhDna hChr;
    CHECK(draw::body::DhDna::fromBytes(reinterpret_cast<const uint8_t*>(chrWrap.constData()), size_t(chrWrap.size()), &hChr));
    CHECK(hChr.OverallSize == 8u && hChr.Speed == 4u);
    const uint8_t zeros[draw::body::kDnaBytes] = {};
    CHECK(!draw::body::DhDna::fromBytes(zeros, sizeof zeros, &hChr));
    CHECK(!draw::body::DhDna::fromBytes(human24, 12u, &hChr));

    // Default human stand() solver matches expected hip heights & suit delta.
    constexpr uint32_t B = draw::body::kBones;
    float hBones[B * 12u] = {}, hPivots[B * 3u] = {};
    draw::body::stand(def, false, hBones, hPivots);
    const auto hMorph = draw::body::morphology(def, false);
    CHECK(near(hMorph.hipHeight, 2.9572875f, 1e-4f));
    CHECK(near(hPivots[0 * 3 + 2], 3.8981535f, 1e-3f)); // upper torso
    CHECK(near(hPivots[1 * 3 + 2], 2.9572875f, 1e-4f)); // waist
    CHECK(near(hPivots[7 * 3 + 2], 5.121908f, 1e-3f));

    // Real Flycanthrope.chr DNA bytes (matches drydock-public figure/mod.rs:623): feathered winged + 6-seg tail biped.
    const QByteArray flyHex = QByteArrayLiteral("f6ce8697a1147186b000b86f5439d182a4fcc67756527800");
    const QByteArray flyBytes = QByteArray::fromHex(flyHex);
    CHECK(flyBytes.size() == int(draw::body::kDnaBytes));
    draw::body::DhDna fly;
    CHECK(draw::body::DhDna::fromBytes(reinterpret_cast<const uint8_t*>(flyBytes.constData()), size_t(flyBytes.size()), &fly));
    CHECK(fly.hasWings());
    CHECK(fly.hasArms());
    CHECK(fly.ArmPairs == 2u);
    CHECK(fly.LegPairs == 1u);
    CHECK(fly.TailType != 0u);
    CHECK(fly.TailVertebrae == 3u);
    CHECK(fly.skinFamily() == 3); // Feathers/Fur -> FurFeathers

    const auto flyMorph = draw::body::morphology(fly, false);
    CHECK(flyMorph.hasWings && flyMorph.hasArms);
    CHECK(flyMorph.armPairs == 2u && flyMorph.tailCount == 6u);
    CHECK(flyMorph.hipHeight > 1.5f && std::isfinite(flyMorph.backUpRad));

    float fBones[B * 12u] = {}, fPivots[B * 3u] = {};
    draw::body::stand(fly, false, fBones, fPivots);
    for (uint32_t b = 0; b < B; ++b) {
        const float* m = fBones + b * 12u;
        for (int k = 0; k < 12; ++k)
            CHECK(std::isfinite(m[k]));
        const float r0 = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
        const float r1 = m[4] * m[4] + m[5] * m[5] + m[6] * m[6];
        const float r2 = m[8] * m[8] + m[9] * m[9] + m[10] * m[10];
        CHECK(near(r0, 1.f, 1e-3f) && near(r1, 1.f, 1e-3f) && near(r2, 1.f, 1e-3f));
    }

    // Build synthetic Flycanthrope pieces including WingLeft/Right, Tail, Ear, Nose, Eye, Mouth, Crest.
    auto makeWeightedPiece = [](const char* grpName, float u0, float v0, float u1, float v1,
                                bool hasPivot = true, const char* objName = "Piece") -> draw::Mesh3dsData {
        QByteArray verts;
        appendU16(verts, 3u);
        const float pts[9] = {0.f, 0.f, 0.f, 0.8f, 0.f, 0.f, 0.f, 0.8f, 0.4f};
        for (float p : pts) appendF32(verts, p);
        QByteArray uvs;
        appendU16(uvs, 3u);
        const float uvData[6] = {u0, v0, u1, v0, u0, v1};
        for (float u : uvData) appendF32(uvs, u);
        QByteArray faces;
        appendU16(faces, 1u);
        appendU16(faces, 0u); appendU16(faces, 1u); appendU16(faces, 2u); appendU16(faces, 0u);
        for (int i = 0; i < 3; ++i) { appendF32(faces, 0.f); appendF32(faces, 0.f); appendF32(faces, 1.f); }
        QByteArray gName(grpName, int(std::strlen(grpName)) + 1);
        QByteArray gPts;
        appendU16(gPts, hasPivot ? 4u : 3u);
        for (int i = 0; i < 3; ++i) {
            appendF32(gPts, pts[i * 3 + 0]); appendF32(gPts, pts[i * 3 + 1]); appendF32(gPts, pts[i * 3 + 2]);
            appendF32(gPts, 1.f);
        }
        if (hasPivot) {
            appendF32(gPts, 0.f); appendF32(gPts, 0.f); appendF32(gPts, 0.f); appendF32(gPts, 0.f);
        }
        const QByteArray grp = make3dsChunk(0x4112, make3dsChunk(0x4113, gName) + make3dsChunk(0x4114, gPts));
        const QByteArray mesh = make3dsChunk(0x4100, make3dsChunk(0x4110, verts) + make3dsChunk(0x4140, uvs) +
                                                     make3dsChunk(0x4120, faces) + grp);
        QByteArray objBody(objName, int(std::strlen(objName)) + 1);
        objBody.append(mesh);
        draw::Mesh3dsData md;
        CHECK(draw::Actors::parse3dsN(make3dsChunk(0x4D4D, make3dsChunk(0x3D3D, make3dsChunk(0x4000, objBody))), &md));
        return md;
    };

    QStringList requested;
    draw::body::Pieces flyReader = [&](const QString& name, draw::Mesh3dsData* out) -> bool {
        requested.append(name);
        if (name.startsWith(QStringLiteral("WingLeft")))
            *out = makeWeightedPiece("UpperArmLeft", 0.05f, 0.90f, 0.45f, 0.99f, false, "WingTwoSided");
        else if (name.startsWith(QStringLiteral("WingRight")))
            *out = makeWeightedPiece("UpperArmRight", 0.55f, 0.90f, 0.95f, 0.99f, false, "WingTwoSided");
        else if (name.contains(QStringLiteral("Tail")))
            *out = makeWeightedPiece("Tail0", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("Skull")) || name.contains(QStringLiteral("Eye")) ||
                 name.contains(QStringLiteral("Ear")) || name.contains(QStringLiteral("Nose")) ||
                 name.contains(QStringLiteral("Mouth")) || name.contains(QStringLiteral("Horn")) ||
                 name.contains(QStringLiteral("Crest")))
            *out = makeWeightedPiece("Head", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("Neck")))
            *out = makeWeightedPiece("Neck00", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("ArmLeft")))
            *out = makeWeightedPiece("UpperArmLeft", 0.05f, 0.30f, 0.20f, 0.45f, false);
        else if (name.contains(QStringLiteral("ArmRight")))
            *out = makeWeightedPiece("UpperArmRight", 0.05f, 0.30f, 0.20f, 0.45f, false);
        else if (name.contains(QStringLiteral("HandLeft")))
            *out = makeWeightedPiece("HandLeft", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("HandRight")))
            *out = makeWeightedPiece("HandRight", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("LegLeft")))
            *out = makeWeightedPiece("ThighLeft", 0.05f, 0.30f, 0.20f, 0.45f, false);
        else if (name.contains(QStringLiteral("LegRight")))
            *out = makeWeightedPiece("ThighRight", 0.05f, 0.30f, 0.20f, 0.45f, false);
        else if (name.contains(QStringLiteral("FootLeft")))
            *out = makeWeightedPiece("FootLeft", 0.05f, 0.30f, 0.20f, 0.45f);
        else if (name.contains(QStringLiteral("FootRight")))
            *out = makeWeightedPiece("FootRight", 0.05f, 0.30f, 0.20f, 0.45f);
        else
            *out = makeWeightedPiece("Torso", 0.05f, 0.30f, 0.20f, 0.45f);
        return true;
    };

    draw::body::Figure flyFig;
    CHECK(draw::body::build(fly, false, flyReader, &flyFig));
    bool sawBody = false, sawHead = false, sawTail = false, sawWing = false;
    for (float s : qAsConst(flyFig.slot)) {
        if (near(s, 1.f)) sawBody = true;
        if (near(s, 2.f)) sawHead = true;
        if (near(s, 3.f)) sawTail = true;
        if (near(s, 4.f)) sawWing = true;
    }
    CHECK(sawBody && sawHead && sawTail && sawWing);
    bool askedWing = false, askedTail = false;
    for (const QString& n : qAsConst(requested)) {
        if (n.startsWith(QStringLiteral("WingLeft"))) askedWing = true;
        if (n.contains(QStringLiteral("Tail5"))) askedTail = true;
    }
    CHECK(askedWing && askedTail);
    // Two-sided wings emit 2 triangles (6 indices) per input triangle.
    int wingVerts = 0;
    for (float s : qAsConst(flyFig.slot))
        if (near(s, 4.f)) ++wingVerts;
    CHECK(wingVerts >= 6);

    // Wiring through Actors::setSpeciesDnaLookup produces more triangles for Flycanthrope than default human!
    draw::Actors actors;
    actors.setBodyPiecesForTest(flyReader);
    actors.setSpeciesDnaLookup([&](const QString& sp, QByteArray* outBytes) -> bool {
        if (sp == QStringLiteral("Flycanthrope")) {
            *outBytes = flyBytes;
            return true;
        }
        return false;
    });
    OsmArchetypeDesc humDesc = {}, flyDesc = {};
    std::memcpy(humDesc.species_key, "Human", 5);
    std::memcpy(flyDesc.species_key, "Flycanthrope", 12);
    const OsmArchetype humArch = actors.archetypeFromSpecies(QStringLiteral("m"), &humDesc);
    const OsmArchetype flyArch = actors.archetypeFromSpecies(QStringLiteral("m"), &flyDesc);
    uint32_t humNear = 0, flyNear = 0;
    CHECK(actors.archetypeMeshCountsForTest(QStringLiteral("m"), humArch, &humNear, nullptr, nullptr));
    CHECK(actors.archetypeMeshCountsForTest(QStringLiteral("m"), flyArch, &flyNear, nullptr, nullptr));
    CHECK(flyNear > humNear);
}

TEST(scene_lights_point_light_brightens_actor_offscreen_gl32)
{
    const char* fs = draw::Actors::fragmentShaderSource();
    const char* pfs = draw::Actors::propFragmentShaderSource();
    CHECK(containsStr(fs, "u_useSceneLights"));
    CHECK(containsStr(fs, "u_sunDir"));
    CHECK(containsStr(fs, "u_sunColor"));
    CHECK(containsStr(fs, "u_bareSkinTex"));
    CHECK(containsStr(fs, "u_wingTex"));
    CHECK(containsStr(fs, "1.0 + max(att.x * dist"));
    CHECK(containsStr(pfs, "u_useSceneLights"));
    CHECK(containsStr(pfs, "u_sunColor"));

    QSurfaceFormat fmt;
    fmt.setVersion(3, 2);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    QOpenGLContext ctx;
    ctx.setFormat(fmt);
    if (!ctx.create() || ctx.format().version() < qMakePair(3, 2) || ctx.isOpenGLES())
        return; // Headless environment without GL 3.2 Core context: shader contracts above already verified.
    QOffscreenSurface surf;
    surf.setFormat(ctx.format());
    surf.create();
    if (!surf.isValid() || !ctx.makeCurrent(&surf))
        return;

    QOpenGLFunctions* f = ctx.functions();
    constexpr int W = 64, H = 64;
    GLuint fbo = 0, colTex = 0, depthRb = 0;
    f->glGenFramebuffers(1, &fbo);
    f->glGenTextures(1, &colTex);
    f->glGenRenderbuffers(1, &depthRb);
    f->glBindTexture(GL_TEXTURE_2D, colTex);
    f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    f->glBindRenderbuffer(GL_RENDERBUFFER, depthRb);
    f->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    f->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colTex, 0);
    f->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
    CHECK(f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    f->glViewport(0, 0, W, H);

    // Simple camera at (0, -8, 3) looking along +Y at actor at origin (0, 0, 0).
    // Model matrix maps local P -> eye P_eye = R * (P - eye), with X right, Y up (=local Z), Z back (=local -Y).
    const double model[16] = {
        1.0,  0.0,  0.0,  0.0,
        0.0,  0.0, -1.0,  0.0,
        0.0,  1.0,  0.0,  0.0,
        0.0, -3.0, -8.0,  1.0,
    };
    const double proj[16] = {
        1.5, 0.0,  0.0,   0.0,
        0.0, 1.5,  0.0,   0.0,
        0.0, 0.0, -1.02, -1.0,
        0.0, 0.0, -0.2,   0.0,
    };

    draw::Actors actors;
    OsmArchetypeDesc desc = {};
    std::memcpy(desc.species_key, "human", 5);
    const OsmArchetype arch = actors.archetypeFromSpecies(QStringLiteral("m"), &desc);
    CHECK(arch != 0);
    OsmActorInstance inst = {};
    inst.actor_id = 1;
    inst.archetype = arch;
    inst.xform[0] = 1.f; inst.xform[5] = 1.f; inst.xform[10] = 1.f;
    inst.tint_rgba = 0xffffffffu;
    inst.light[3] = -1.f; // use scene/ambient lighting
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_WORLD, 0u, &inst, sizeof inst, 1u) == 1u);

    auto measureMaxRgb = [&]() -> std::array<int, 3> {
        f->glClearColor(0.f, 0.f, 0.f, 1.f);
        f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        // Set world matrix lookup hook to return `model`.
        static double s_worldMat[16];
        std::memcpy(s_worldMat, model, sizeof model);
        static double s_idMat[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        actors.setMatrixHooksForTest(
            [](const void*, const void*) -> const double* { return s_worldMat; },
            []() -> const double* { return s_idMat; },
            4);
        struct FakeWorld { uint32_t pad; uint32_t id; } fakeWorld{0u, 1u};
        actors.setFrameContext(&fakeWorld, &fakeWorld);
        actors.renderWorld(&fakeWorld, proj);
        uint8_t px[W * H * 4] = {};
        f->glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
        int mr = 0, mg = 0, mb = 0;
        for (int i = 0; i < W * H; ++i) {
            mr = std::max(mr, int(px[i * 4 + 0]));
            mg = std::max(mg, int(px[i * 4 + 1]));
            mb = std::max(mb, int(px[i * 4 + 2]));
        }
        return {mr, mg, mb};
    };

    // Pass 1: dark night, no sun, no streetlamp.
    draw::Actors::SceneLights night;
    night.valid = true;
    night.ambient = 0.05f;
    night.sunCount = 0u;
    night.lightCount = 0u;
    actors.setSceneLights(night);
    const auto darkRgb = measureMaxRgb();
    CHECK(darkRgb[0] > 0 && darkRgb[0] < 40);

    // Pass 2: same dark night + warm sodium streetlamp right in front of actor (local pos = (0, -3, 3.5)).
    // P_eye = (0, 3.5 - 3, -( -3 - (-8) )) = (0, 0.5, -5.0).
    draw::Actors::SceneLights lamp = night;
    lamp.lightCount = 1u;
    lamp.lights[0].posEye[0] = 0.f;
    lamp.lights[0].posEye[1] = 0.5f;
    lamp.lights[0].posEye[2] = -5.0f;
    lamp.lights[0].color[0] = 1.0f;
    lamp.lights[0].color[1] = 0.70f;
    lamp.lights[0].color[2] = 0.35f;
    lamp.lights[0].kL = 0.005f;
    lamp.lights[0].kQ = 0.0004f;
    lamp.lights[0].cosInner = -2.f;
    lamp.lights[0].cosOuter = -2.f;
    actors.setSceneLights(lamp);
    const auto litRgb = measureMaxRgb();
    CHECK(litRgb[0] > darkRgb[0] + 100);
    CHECK(litRgb[0] > litRgb[1] && litRgb[1] > litRgb[2]);

    f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    f->glDeleteRenderbuffers(1, &depthRb);
    f->glDeleteTextures(1, &colTex);
    f->glDeleteFramebuffers(1, &fbo);
    ctx.doneCurrent();
}

TEST(bubble_anchor_head_lift_and_scaling)
{
    // Helper to build a custom .osmm v2 rig whose "head" joint has invBind origin at (0, 0, headZ).
    auto buildHeadRig = [](float headZ) -> QByteArray {
        QByteArray rig;
        rig.append("OSMM", 4);
        appendU32(rig, 2u);
        appendU32(rig, 4u); // verts
        appendU32(rig, 6u); // indices
        appendU32(rig, 2u); // joints
        appendU32(rig, 1u); // clips
        const float pos[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (float f : pos) appendF32(rig, f);
        for (int i = 0; i < 4; ++i) { appendF32(rig, 0); appendF32(rig, 0); appendF32(rig, 1); }
        for (int i = 0; i < 4; ++i) { appendF32(rig, float(i & 1)); appendF32(rig, float((i >> 1) & 1)); }
        const uint32_t idx[6] = {0, 1, 2, 0, 1, 3};
        for (uint32_t u : idx) appendU32(rig, u);
        for (int i = 0; i < 4; ++i) { appendU8(rig, 0); appendU8(rig, 1); appendU8(rig, 0); appendU8(rig, 0); }
        for (int i = 0; i < 4; ++i) { appendU8(rig, 255); appendU8(rig, 0); appendU8(rig, 0); appendU8(rig, 0); }
        const char* names[2] = {"root", "head"};
        const int16_t parents[2] = {-1, 0};
        const float invZ[2] = {0.f, -headZ};
        const float restZ[2] = {0.f, headZ};
        for (int j = 0; j < 2; ++j) {
            appendFixedStr(rig, names[j], 32);
            appendI16(rig, parents[j]);
            appendI16(rig, 0);
            appendIdentity3x4(rig, 0.f, 0.f, invZ[j]);
            appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, restZ[j]);
            appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, 0.f); appendF32(rig, 1.f);
            appendF32(rig, 1.f); appendF32(rig, 1.f); appendF32(rig, 1.f);
        }
        rig.append("idle", 4);
        appendU8(rig, 0);
        return rig;
    };

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QHash<QString, QByteArray> files;
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("short.osmm"), buildHeadRig(2.4f)));
    CHECK(writePackFile(QDir(tmp.path()), files, QStringLiteral("custom0.osmm"), buildHeadRig(0.0f)));
    mods::Packs packs;
    CHECK(packs.registerPack(QStringLiteral("headpack"), QStringLiteral("npc"), QDir(tmp.path()), true, files));

    draw::Actors actors;
    actors.setPacks(&packs);

    // 1. Human (headPivot[2] = 4.6, bodyScale = 1.0)
    OsmArchetypeDesc humDesc = {};
    std::memcpy(humDesc.species_key, "human", 5);
    humDesc.body_scale_hint = 1.0f;
    const OsmArchetype humArch = actors.archetypeFromSpecies(QStringLiteral("m"), &humDesc);
    CHECK(humArch != 0);

    // 2. Short species/rig (headPivot[2] = 2.4, bodyScale = 0.9)
    OsmArchetypeDesc shortDesc = {};
    std::memcpy(shortDesc.custom_pack_id, "headpack", 8);
    std::memcpy(shortDesc.custom_rig_file, "short.osmm", 10);
    shortDesc.body_scale_hint = 0.9f;
    const OsmArchetype shortArch = actors.archetypeFromSpecies(QStringLiteral("m"), &shortDesc);
    CHECK(shortArch != 0);

    // 3. Custom rig with headPivot[2] = 0.0 (fallback to 6.2 * bodyScale), bodyScale = 1.1
    OsmArchetypeDesc customDesc = {};
    std::memcpy(customDesc.custom_pack_id, "headpack", 8);
    std::memcpy(customDesc.custom_rig_file, "custom0.osmm", 12);
    customDesc.body_scale_hint = 1.1f;
    const OsmArchetype customArch = actors.archetypeFromSpecies(QStringLiteral("m"), &customDesc);
    CHECK(customArch != 0);

    // Tilted local up = (0, 1, 0) with p.scale = 1.25 baked into column 2 (xform[2,6,10] = (0, 1.25, 0)),
    // foot at (10, 20, 30).
    auto makeInst = [](uint32_t id, OsmArchetype arch) {
        OsmActorInstance inst = {};
        inst.actor_id = id;
        inst.archetype = arch;
        inst.xform[0] = 1.25f; inst.xform[1] = 0.f;    inst.xform[2] = 0.f;    inst.xform[3] = 10.f;
        inst.xform[4] = 0.f;   inst.xform[5] = 0.f;    inst.xform[6] = 1.25f;  inst.xform[7] = 20.f;
        inst.xform[8] = 0.f;   inst.xform[9] = -1.25f; inst.xform[10] = 0.f;   inst.xform[11] = 30.f;
        inst.light[3] = -1.f;
        return inst;
    };

    const OsmActorInstance list[3] = {
        makeInst(101u, humArch),
        makeInst(102u, shortArch),
        makeInst(103u, customArch),
    };
    QVector<draw::Actors::AcceptedAnchor> anchors;
    CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_WORLD, 0u, list, sizeof(OsmActorInstance), 3u, &anchors) == 3u);
    CHECK(anchors.size() == 3);

    // Human: headTopLocal = (4.6 + 1.4) * 1.0 = 6.0 -> y = 20 + 1.25 * 6.0 = 27.5
    CHECK(anchors[0].actorId == 101u);
    CHECK(near(anchors[0].pos[0], 10.f) && near(anchors[0].pos[1], 27.5f) && near(anchors[0].pos[2], 30.f));

    // Short: headTopLocal = (2.4 + 1.4) * 0.9 = 3.42 (NOT clamped to 6.2) -> y = 20 + 1.25 * 3.42 = 24.275
    CHECK(anchors[1].actorId == 102u);
    CHECK(near(anchors[1].pos[0], 10.f) && near(anchors[1].pos[1], 24.275f) && near(anchors[1].pos[2], 30.f));

    // Custom rig (headPivot[2] == 0.0): headTopLocal = 6.2 * 1.1 = 6.82 -> y = 20 + 1.25 * 6.82 = 28.525
    CHECK(anchors[2].actorId == 103u);
    CHECK(near(anchors[2].pos[0], 10.f) && near(anchors[2].pos[1], 28.525f) && near(anchors[2].pos[2], 30.f));
}

TEST(frustum_sphere_culling_and_degenerate_mvp)
{
    // Standard OpenGL perspective projection looking down -Z.
    const float mvp[16] = {
        1.5f, 0.f,  0.f,    0.f,
        0.f,  1.5f, 0.f,    0.f,
        0.f,  0.f, -1.02f, -1.f,
        0.f,  0.f, -0.2f,   0.f,
    };

    const float inFront[3] = {0.f, 0.f, -20.f};
    const float behind[3] = {0.f, 0.f, 20.f};
    const float farLeft[3] = {-40.f, 0.f, -20.f};
    const float farRight[3] = {40.f, 0.f, -20.f};
    const float farAbove[3] = {0.f, 40.f, -20.f};
    const float farBelow[3] = {0.f, -40.f, -20.f};
    // Left plane at z=-20 is x=-13.333; x=-15 is 1.387 units outside the left plane -> inside radius 5.5, outside radius 1.0.
    const float straddleLeft[3] = {-15.f, 0.f, -20.f};

    CHECK(draw::Actors::isSphereInFrustum(mvp, inFront, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, behind, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, farLeft, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, farRight, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, farAbove, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, farBelow, 5.5f));
    CHECK(draw::Actors::isSphereInFrustum(mvp, straddleLeft, 5.5f));
    CHECK(!draw::Actors::isSphereInFrustum(mvp, straddleLeft, 1.0f));

    // Degenerate zero or NaN mvp must safely return true (never cull everything).
    const float zeroMvp[16] = {};
    CHECK(draw::Actors::isSphereInFrustum(zeroMvp, behind, 5.5f));
    CHECK(draw::Actors::isSphereInFrustum(zeroMvp, farLeft, 5.5f));
    float nanMvp[16] = {};
    std::memcpy(nanMvp, mvp, sizeof mvp);
    nanMvp[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(draw::Actors::isSphereInFrustum(nanMvp, behind, 5.5f));
}

TEST(world_vs_ship_lod_thresholds_and_shader_blend_guard)
{
    // World LOD thresholds: >= 150 -> 0, >= 48 -> 1, else 2.
    CHECK(draw::Actors::selectMeshLod(160.f, false, true, true) == 0u);
    CHECK(draw::Actors::selectMeshLod(150.f, false, true, true) == 0u);
    CHECK(draw::Actors::selectMeshLod(120.f, false, true, true) == 1u);
    CHECK(draw::Actors::selectMeshLod(48.f, false, true, true) == 1u);
    CHECK(draw::Actors::selectMeshLod(47.f, false, true, true) == 2u);

    // Ship LOD thresholds: >= 110 -> 0, >= 18 -> 1, else 2.
    CHECK(draw::Actors::selectMeshLod(115.f, true, true, true) == 0u);
    CHECK(draw::Actors::selectMeshLod(110.f, true, true, true) == 0u);
    CHECK(draw::Actors::selectMeshLod(20.f, true, true, true) == 1u);
    CHECK(draw::Actors::selectMeshLod(18.f, true, true, true) == 1u);
    CHECK(draw::Actors::selectMeshLod(17.f, true, true, true) == 2u);

    // Missing mid/far fallbacks.
    CHECK(draw::Actors::selectMeshLod(120.f, false, false, true) == 0u);
    CHECK(draw::Actors::selectMeshLod(10.f, false, true, false) == 1u);
    CHECK(draw::Actors::selectMeshLod(10.f, false, false, false) == 0u);

    // Shader blend > 0.001 guard in both main and shadow vertex shaders.
    CHECK(containsStr(draw::Actors::vertexShaderSource(), "blend > 0.001"));
    CHECK(containsStr(draw::Actors::shadowVertexShaderSource(), "blend > 0.001"));

    // Camera-inside-AABB safety helper.
    const float eye[3] = {0.f, 0.f, 0.f};
    const float loIn[3] = {-10.f, -10.f, -10.f};
    const float hiIn[3] = {10.f, 10.f, 10.f};
    const float loOut[3] = {1.f, -10.f, -10.f};
    const float hiOut[3] = {10.f, 10.f, 10.f};
    CHECK(draw::Actors::isPointInAabb(eye, loIn, hiIn));
    CHECK(!draw::Actors::isPointInAabb(eye, loOut, hiOut));
    const float onEdge[3] = {1.f, 0.f, 0.f};
    CHECK(draw::Actors::isPointInAabb(onEdge, loOut, hiOut));
}

TEST(world_frustum_culling_and_occlusion_teardown_offscreen_gl32)
{
    QSurfaceFormat fmt;
    fmt.setVersion(3, 2);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    QOpenGLContext ctx;
    ctx.setFormat(fmt);
    if (!ctx.create() || ctx.format().version() < qMakePair(3, 2) || ctx.isOpenGLES())
        return;
    QOffscreenSurface surf;
    surf.setFormat(ctx.format());
    surf.create();
    if (!surf.isValid() || !ctx.makeCurrent(&surf))
        return;

    QOpenGLFunctions* f = ctx.functions();
    constexpr int W = 64, H = 64;
    GLuint fbo = 0, colTex = 0, depthRb = 0;
    f->glGenFramebuffers(1, &fbo);
    f->glGenTextures(1, &colTex);
    f->glGenRenderbuffers(1, &depthRb);
    f->glBindTexture(GL_TEXTURE_2D, colTex);
    f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    f->glBindRenderbuffer(GL_RENDERBUFFER, depthRb);
    f->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    f->glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colTex, 0);
    f->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
    CHECK(f->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    f->glViewport(0, 0, W, H);

    // Clear any pre-existing GL error before exercising Actors.
    while (f->glGetError() != GL_NO_ERROR) {}

    // Camera at (0, -8, 3) looking along +Y.
    static double s_worldMat[16] = {
        1.0,  0.0,  0.0,  0.0,
        0.0,  0.0, -1.0,  0.0,
        0.0,  1.0,  0.0,  0.0,
        0.0, -3.0, -8.0,  1.0,
    };
    static double s_idMat[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    const double proj[16] = {
        1.5, 0.0,  0.0,   0.0,
        0.0, 1.5,  0.0,   0.0,
        0.0, 0.0, -1.02, -1.0,
        0.0, 0.0, -0.2,   0.0,
    };

    {
        draw::Actors actors;
        OsmArchetypeDesc desc = {};
        std::memcpy(desc.species_key, "human", 5);
        const OsmArchetype arch = actors.archetypeFromSpecies(QStringLiteral("m"), &desc);
        CHECK(arch != 0);

        auto makeAt = [&](uint32_t id, float x, float y, float z) {
            OsmActorInstance inst = {};
            inst.actor_id = id;
            inst.archetype = arch;
            inst.xform[0] = 1.f; inst.xform[5] = 1.f; inst.xform[10] = 1.f;
            inst.xform[3] = x; inst.xform[7] = y; inst.xform[11] = z;
            inst.tint_rgba = 0xffffffffu;
            inst.light[3] = -1.f;
            return inst;
        };

        // 2 visible (one close < kOcclusionExemptFt, one far >= kOcclusionExemptFt) + 2 outside frustum.
        const OsmActorInstance batch[4] = {
            makeAt(1u,   0.f,   0.f, 0.f), // in frustum, dist ~8.5 ft
            makeAt(2u,   0.f,  80.f, 0.f), // in frustum, dist ~88 ft (>= 60 ft occlusion cell, pxH ~3.3 at 64px)
            makeAt(3u,   0.f, -80.f, 0.f), // behind camera
            makeAt(4u, 200.f,  20.f, 0.f), // far right outside frustum
        };
        CHECK(actors.submit(QStringLiteral("m"), OSM_FRAME_WORLD, 0u, batch, sizeof(OsmActorInstance), 4u) == 4u);

        actors.setMatrixHooksForTest(
            [](const void*, const void*) -> const double* { return s_worldMat; },
            []() -> const double* { return s_idMat; },
            4);
        struct FakeWorld { uint32_t pad; uint32_t id; } fakeWorld{0u, 1u};
        actors.setFrameContext(&fakeWorld, &fakeWorld);

        // Frame 1: frustum culls actors 3 and 4; actor 2 issues an occlusion query.
        f->glClearColor(0.f, 0.f, 0.f, 1.f);
        f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        actors.renderWorld(&fakeWorld, proj);
        CHECK(actors.drawnLast(OSM_FRAME_WORLD, 0u) == 2u);

        // Frame 2: harvests query for actor 2 cleanly with open depth buffer.
        f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        actors.renderWorld(&fakeWorld, proj);
        CHECK(actors.drawnLast(OSM_FRAME_WORLD, 0u) == 2u);
    }

    // Actors destructor above must cleanly delete occlusion query objects and GL buffers with no GL errors.
    CHECK(f->glGetError() == GL_NO_ERROR);

    f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    f->glDeleteRenderbuffers(1, &depthRb);
    f->glDeleteTextures(1, &colTex);
    f->glDeleteFramebuffers(1, &fbo);
    ctx.doneCurrent();
}
