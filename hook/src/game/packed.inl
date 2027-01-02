// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the packed form of a part.
#pragma once

#include "modlimits.h"

#include <QDataStream>

#include <cmath>
#include <cstdint>
#include <limits>

namespace ship {

namespace detail {

// AuPointTexN and what AuScPoint adds (OpenShoresMain@063e763 src/lib/math/auscface.h:506-533).
inline bool readPackedCorner(QDataStream& in, PackedCorner* c)
{
    double nx = 0, ny = 0, nz = 0;
    float u = 0, v = 0;
    quint8 has = 0;
    in >> c->at[0] >> c->at[1] >> c->at[2] >> u >> v >> nx >> ny >> nz >> has;
    const int more = (has & 0x02 ? 8 : 0) + (has & 0x04 ? 4 : 0) + (has & 0x10 ? 11 : 0);
    if (more && in.skipRawData(more) != more)
        return false;
    c->uv[0] = u;
    c->uv[1] = v;
    c->normal[0] = float(nx);
    c->normal[1] = float(ny);
    c->normal[2] = float(nz);
    const auto sane = [](double d) { return std::fabs(d) < 1e6; }; // false for NaN and infinity too
    return in.status() == QDataStream::Ok && sane(c->at[0]) && sane(c->at[1]) && sane(c->at[2]);
}

} // namespace detail

template <class Each> bool readPacked(const QByteArray& packed, PackedPart* part, Each&& each)
{
    if (part)
        *part = PackedPart{};
    // AuScPart::Pack (OpenShoresMain@063e763 src/lib/data/designs/auscparts.cpp:534-542): type byte, then AuScPart.
    QDataStream in(packed);
    in.setVersion(QDataStream::Qt_4_1);
    quint8 type = 0, bits = 0, version = 0;
    in >> type;
    if (in.status() != QDataStream::Ok || (type != 1 && type != 4)) // Part_Mesh (1) or Part_Hull (4)
        return false;

    // AuScPart::operator<< (auscparts.cpp:475-520).
    in >> bits;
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
    const bool isOmitted = (bits & 0x04) != 0; // BIT_Omit
    if (part) {
        part->type = int(type);
        part->isOmitted = isOmitted;
    }

    if (version >= 0x12) {
        qint64 steamId = 0;
        QString archName;
        in >> steamId >> archName;
    } else if (version >= 0x03) {
        quint32 archId = 0;
        QString archName;
        in >> archId >> archName;
    }
    if (version >= 0x10) {
        QString group;
        in >> group;
    }
    if (in.status() != QDataStream::Ok)
        return false;

    // AuScFaceList (math/auscface.cpp:4236-4279) with AuScFace attributes (:1156-1250).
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
        if (has & 0x01) {
            if (in.skipRawData(1) != 1) // color theme
                return false;
        }
        quint8 texIndex = 0;
        if (has & 0x02) {
            in >> texIndex; // texture index (0..14)
            if (in.status() != QDataStream::Ok)
                return false;
        }
        float opacity = 1.f;
        if (has & 0x04) {
            in >> opacity;
            if (in.status() != QDataStream::Ok)
                return false;
        }
        // Paint (QColor: 11 bytes), reflectivity, self-illumination, shine, effect.
        const int after = (has & 0x08 ? 11 : 0) + (has & 0x10 ? 4 : 0) + (has & 0x20 ? 4 : 0) + (has & 0x40 ? 4 : 0) + (has & 0x80 ? 1 : 0);
        if (after && in.skipRawData(after) != after)
            return false;

        quint32 count = faceType; // triangle: 1, quad: 2
        if (faceType == 3) {
            quint32 edges = 0;
            in >> edges;
            if (in.status() != QDataStream::Ok)
                return false;
            const uint64_t edgeBytes = uint64_t(edges) * 48;
            if (edgeBytes > uint64_t(packed.size()) || edgeBytes > uint64_t(std::numeric_limits<int>::max()))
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
            PackedCorner corners[3];
            if (!detail::readPackedCorner(in, &corners[0]) || !detail::readPackedCorner(in, &corners[1]) || !detail::readPackedCorner(in, &corners[2]))
                return false;
            corners[0].texIndex = texIndex;
            corners[1].texIndex = texIndex;
            corners[2].texIndex = texIndex;
            corners[0].isPainted = corners[1].isPainted = corners[2].isPainted = (has & 0x08) != 0;
            each(corners, opacity);
        }
    }
    return in.status() == QDataStream::Ok;
}

} // namespace ship
