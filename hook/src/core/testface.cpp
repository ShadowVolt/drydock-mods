// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the layout of a packed part and its faces.
#include "testface.h"

#include <QDataStream>
#include <QRegularExpression>
#include <QVector>
#include <algorithm>
#include <cmath>

namespace {

struct Vec
{
    double x = 0, y = 0, z = 0;
};
Vec operator+(const Vec& a, const Vec& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(const Vec& a, const Vec& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(const Vec& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(const Vec& a, const Vec& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec& a) { return std::sqrt(dot(a, a)); }
Vec unit(const Vec& a) { return a * (1.0 / length(a)); }
void put(double out[3], const Vec& a) { out[0] = a.x; out[1] = a.y; out[2] = a.z; }

struct Corner
{
    Vec at;
    double u = 0, v = 0;
};
struct Triangle
{
    Corner c[3];
};

constexpr int kMostTriangles = 2000;
constexpr quint32 kMostEdges = 20000;
constexpr double kFlatFt = 0.01;      // how far a corner may lie off the plane
constexpr double kRectangle = 0.01;   // how much of the area may be missing or too much
constexpr double kSmallestFt = 0.05;
constexpr double kLevelCos = 0.99939; // 2 degrees

// AuPointTexN and what AuScPoint adds (OpenShoresMain@063e763 src/lib/math/auscface.h:506-533).
bool readCorner(QDataStream& in, Corner* c)
{
    Vec normal;
    float u = 0, v = 0;
    quint8 has = 0;
    in >> c->at.x >> c->at.y >> c->at.z >> u >> v >> normal.x >> normal.y >> normal.z >> has;
    const int more = (has & 0x02 ? 8 : 0) + (has & 0x04 ? 4 : 0) + (has & 0x10 ? 11 : 0);
    if (more && in.skipRawData(more) != more)
        return false;
    c->u = double(u);
    c->v = double(v);
    const auto sane = [](double d) { return std::fabs(d) < 1e6; }; // false for a NaN too
    return in.status() == QDataStream::Ok && sane(c->at.x) && sane(c->at.y) && sane(c->at.z);
}

enum class Read { Ok, Broken, TooMany };

// AuScFaceList (auscface.cpp:4236-4279) with AuScFace's attributes (auscface.cpp:1156-1250). Keeps the triangles
// of the faces that can be seen.
Read readFaces(QDataStream& in, QVector<Triangle>* seen)
{
    quint32 faces = 0;
    in >> faces;
    int triangles = 0;
    for (quint32 f = 0; f < faces; ++f) {
        quint8 type = 0, has = 0;
        in >> type >> has;
        if (in.status() != QDataStream::Ok || type < 1 || type > 3)
            return Read::Broken;
        const int before = (has & 0x01 ? 1 : 0) + (has & 0x02 ? 1 : 0); // color theme, texture
        if (before && in.skipRawData(before) != before)
            return Read::Broken;
        float opacity = 1;
        if (has & 0x04)
            in >> opacity;
        // Paint, reflectivity, self-illumination, shine, effect.
        const int after = (has & 0x08 ? 11 : 0) + (has & 0x10 ? 4 : 0) + (has & 0x20 ? 4 : 0) + (has & 0x40 ? 4 : 0) +
                          (has & 0x80 ? 1 : 0);
        if (after && in.skipRawData(after) != after)
            return Read::Broken;
        quint32 count = type; // a triangle has one, a quad two
        if (type == 3) {
            quint32 edges = 0;
            in >> edges;
            if (in.status() != QDataStream::Ok)
                return Read::Broken;
            if (edges > kMostEdges)
                return Read::TooMany;
            const int bytes = int(edges) * 48;
            if (bytes && in.skipRawData(bytes) != bytes)
                return Read::Broken;
            in >> count;
        }
        if (in.status() != QDataStream::Ok)
            return Read::Broken;
        if (count > quint32(kMostTriangles - triangles))
            return Read::TooMany;
        triangles += int(count);
        for (quint32 t = 0; t < count; ++t) {
            Triangle tri;
            for (Corner& c : tri.c)
                if (!readCorner(in, &c))
                    return Read::Broken;
            if (opacity > 0)
                seen->append(tri);
        }
    }
    return in.status() == QDataStream::Ok ? Read::Ok : Read::Broken;
}

// Twice the triangle's area, along its front. The game shows a triangle from where it runs clockwise (glFrontFace(GL_CW),
// OpenShoresMain@063e763 src/lib/designer/core/audesignerview.cpp:3282).
Vec frontOf(const Triangle& t)
{
    return cross(t.c[2].at - t.c[0].at, t.c[1].at - t.c[0].at);
}

// The direction in which the texture goes up, from the largest triangle that has one. A null vector if none has.
Vec textureUp(const QVector<Triangle>& seen)
{
    Vec best;
    double area = 0;
    for (const Triangle& t : seen) {
        const Vec a = t.c[1].at - t.c[0].at, b = t.c[2].at - t.c[0].at;
        const double au = t.c[1].u - t.c[0].u, av = t.c[1].v - t.c[0].v;
        const double bu = t.c[2].u - t.c[0].u, bv = t.c[2].v - t.c[0].v;
        const double det = au * bv - bu * av;
        const double size = length(frontOf(t));
        const double most = std::max({std::fabs(au), std::fabs(av), std::fabs(bu), std::fabs(bv)});
        if (!std::isfinite(det) || size <= area || std::fabs(det) <= 1e-6 * most * most || most <= 1e-9)
            continue;
        const Vec up = (b * au - a * bu) * (1.0 / det); // how the place moves when only v grows
        if (length(up) > 0) {
            best = up;
            area = size;
        }
    }
    return best;
}

} // namespace

TagFound findTestTag(const QString& group, TestTag* tag, QString* refusal)
{
    const int at = group.indexOf(QLatin1String("#os"));
    if (at < 0)
        return TagFound::None;
    static const QRegularExpression ours(
        QStringLiteral("#osd(\\d+)-([a-z]+)(?:-(\\d{1,2})(h?))?(?:-z(\\d{2,3}))?"));
    static const QRegularExpression packs(QStringLiteral("#osm(\\d+)-([a-z0-9]+)-([a-z0-9]+)"));
    const QRegularExpressionMatch pack = packs.match(group);
    const QRegularExpressionMatch m = ours.match(group);
    if (!m.hasMatch()) {
        if (pack.hasMatch()) {
            tag->text = pack.captured(0);
            *refusal = QStringLiteral("the pack \"%1\" isn't there").arg(pack.captured(2));
            return TagFound::Refused;
        }
        if (!group.contains(QLatin1String("#osd")) && !group.contains(QLatin1String("#osm")))
            return TagFound::None;
        tag->text = group.mid(at, 32).simplified();
        *refusal = QStringLiteral("the tag can't be read");
        return TagFound::Refused;
    }
    tag->text = m.captured(0);
    tag->kind = m.captured(2);
    if (m.captured(1) != QLatin1String("1")) {
        *refusal = QStringLiteral("version %1 isn't known").arg(m.captured(1));
        return TagFound::Refused;
    }
    static const char* const flat[] = {"nav", "tactical", "status", "ftl"};
    static const char* const standing[] = {"navmap", "sensmap", "damagemap"};
    const auto is = [&](const char* kind) { return tag->kind == QLatin1String(kind); };
    tag->hologram = std::any_of(std::begin(standing), std::end(standing), is);
    if (!tag->hologram && !std::any_of(std::begin(flat), std::end(flat), is)) {
        *refusal = QStringLiteral("the kind \"%1\" isn't known").arg(tag->kind);
        return TagFound::Refused;
    }
    return TagFound::Good;
}

bool readTestFace(const QByteArray& packed, TestFace* face, QString* refusal)
{
    const auto refuse = [refusal](const char* why) {
        *refusal = QLatin1String(why);
        return false;
    };
    // AuScPart::Pack (OpenShoresMain@063e763 src/lib/data/designs/auscparts.cpp:534-542): the type, then the part.
    QDataStream in(packed);
    in.setVersion(QDataStream::Qt_4_1);
    quint8 type = 0, bits = 0, version = 0;
    in >> type;
    if (in.status() != QDataStream::Ok)
        return refuse("its data can't be read");
    if (type != 1) // Part_Mesh
        return refuse("it isn't a plain piece of hull");
    // AuScPart::operator<< (auscparts.cpp:475-514). The clients known here write version 0x11.
    in >> bits;
    if (bits >> 4 == 0x0f)
        in >> version;
    if (version != 0x11)
        return refuse("its data has another version");
    if (bits & 0x04) // BIT_Omit
        return refuse("it is left out of the ship");
    quint32 architect = 0;
    QString name, group;
    in >> architect >> name >> group;

    QVector<Triangle> seen;
    const Read read = readFaces(in, &seen);
    if (read == Read::TooMany)
        return refuse("it has too many triangles");
    if (read == Read::Broken || !in.atEnd())
        return refuse("its data can't be read");

    // Its plane.
    Vec sum;
    double area = 0;
    for (const Triangle& t : seen) {
        sum = sum + frontOf(t);
        area += length(frontOf(t)) / 2;
    }
    if (!(area > 0))
        return refuse("it has nothing to see");
    if (length(sum) / 2 < area * 0.5)
        return refuse("it isn't flat, or has two sides");
    const Vec front = unit(sum);
    const Vec origin = seen[0].c[0].at;
    for (const Triangle& t : seen) {
        if (dot(frontOf(t), front) < 0 && length(frontOf(t)) > 1e-6 * area)
            return refuse("it isn't flat, or has two sides");
        for (const Corner& c : t.c)
            if (std::fabs(dot(c.at - origin, front)) > kFlatFt)
                return refuse("it isn't flat");
    }

    // The rectangle round it, along the edge that makes it smallest.
    const auto span = [&](const Vec& axis, double* low, double* high) {
        *low = 1e300;
        *high = -1e300;
        for (const Triangle& t : seen)
            for (const Corner& c : t.c) {
                const double d = dot(c.at - origin, axis);
                *low = std::min(*low, d);
                *high = std::max(*high, d);
            }
    };
    Vec along;
    double smallest = 1e300;
    for (const Triangle& t : seen)
        for (int i = 0; i < 3; ++i) {
            Vec e = t.c[(i + 1) % 3].at - t.c[i].at;
            e = e - front * dot(e, front);
            if (length(e) < 1e-6)
                continue;
            e = unit(e);
            double l1, h1, l2, h2;
            span(e, &l1, &h1);
            span(cross(e, front), &l2, &h2);
            const double around = (h1 - l1) * (h2 - l2);
            if (around < smallest * (1 - 1e-9)) {
                smallest = around;
                along = e;
            }
        }
    if (std::fabs(smallest - area) > kRectangle * smallest)
        return refuse("it isn't a rectangle");

    // Which of the rectangle's four directions is up.
    face->level = front.z >= kLevelCos;
    Vec wish = textureUp(seen);
    wish = wish - front * dot(wish, front);
    face->upFromTexture = length(wish) > 1e-9;
    if (!face->upFromTexture)
        wish = std::fabs(front.z) >= kLevelCos ? Vec{0, 1, 0} : Vec{0, 0, 1};
    const Vec across = cross(along, front);
    Vec up = along;
    for (const Vec& d : {along * -1, across, across * -1})
        if (dot(d, wish) > dot(up, wish) + 1e-9)
            up = d;
    const Vec right = cross(up, front);

    double left, rightmost, bottom, top;
    span(right, &left, &rightmost);
    span(up, &bottom, &top);
    face->width = rightmost - left;
    face->height = top - bottom;
    if (face->width < kSmallestFt || face->height < kSmallestFt)
        return refuse("it is too small");
    put(face->corner, origin + right * left + up * bottom);
    put(face->right, right);
    put(face->up, up);
    put(face->front, front);
    return true;
}
