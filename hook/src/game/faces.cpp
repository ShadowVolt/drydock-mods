// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): the packed form of a part.
#include "faces.h"

#include "../mods/display_packs.h"

#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ship {

namespace {

constexpr double kFlatFt = 0.01;
constexpr double kFills = 0.99;
constexpr double kSmallestFt = 0.05; // for a screen in a painted piece: less is a forgotten sliver
constexpr double kLevelDegrees = 2.0;
constexpr double kPi = 3.14159265358979323846;

struct Vec3
{
    double x = 0, y = 0, z = 0;
};
Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
Vec3 scale(const Vec3& a, double s) { return a * s; }
Vec3 addScaled(const Vec3& a, const Vec3& b, double s) { return a + b * s; }

struct Vec2
{
    double x = 0, y = 0;
};
double cross2(const Vec2& a, const Vec2& b) { return a.x * b.y - a.y * b.x; }

struct Tri
{
    Vec3 at[3];
    Vec2 uv[3];
    Vec3 front; // outward (from CW winding), twice the triangle's area long
    bool isPainted = false;
};

void axesIn(const Vec3& n, Vec3* a, Vec3* b)
{
    const double c[3] = {std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
    int least = 0;
    if (c[1] < c[least])
        least = 1;
    if (c[2] < c[least])
        least = 2;
    Vec3 e;
    if (least == 0)
        e.x = 1.0;
    else if (least == 1)
        e.y = 1.0;
    else
        e.z = 1.0;
    *a = cross(e, n);
    *a = scale(*a, 1.0 / length(*a));
    *b = cross(n, *a);
}

QVector<Vec2> outlineOf(QVector<Vec2> points)
{
    std::sort(points.begin(), points.end(), [](const Vec2& p, const Vec2& q) {
        return p.x != q.x ? p.x < q.x : p.y < q.y;
    });
    QVector<Vec2> unique;
    unique.reserve(points.size());
    for (const Vec2& p : qAsConst(points))
        if (unique.isEmpty() || unique.last().x != p.x || unique.last().y != p.y)
            unique.append(p);

    const auto half = [](auto begin, auto end) {
        QVector<Vec2> out;
        for (auto it = begin; it != end; ++it) {
            const Vec2& p = *it;
            while (out.size() >= 2) {
                const Vec2& a = out[out.size() - 2];
                const Vec2& b = out[out.size() - 1];
                if (cross2({b.x - a.x, b.y - a.y}, {p.x - a.x, p.y - a.y}) > 0.0)
                    break;
                out.pop_back();
            }
            out.append(p);
        }
        if (!out.isEmpty())
            out.pop_back();
        return out;
    };
    QVector<Vec2> hull = half(unique.cbegin(), unique.cend());
    const QVector<Vec2> upper = half(unique.crbegin(), unique.crend());
    hull += upper;
    return hull;
}

void spanTris(const QVector<Tri>& tris, const Vec3& from, const Vec3& way, double* lo, double* hi)
{
    double a = 1e300, b = -1e300;
    for (const Tri& t : tris)
        for (const Vec3& p : t.at) {
            const double d = dot(p - from, way);
            a = std::min(a, d);
            b = std::max(b, d);
        }
    *lo = a;
    *hi = b;
}

void spanIn(const QVector<Vec2>& outline, const Vec3& a, const Vec3& b, const Vec3& way, double* lo, double* hi)
{
    const double wx = dot(a, way), wy = dot(b, way);
    double mn = 1e300, mx = -1e300;
    for (const Vec2& p : outline) {
        const double v = p.x * wx + p.y * wy;
        mn = std::min(mn, v);
        mx = std::max(mx, v);
    }
    *lo = mn;
    *hi = mx;
}

// Direction in which texture v grows, from the largest triangle that has valid UVs.
bool textureUp(const QVector<Tri>& tris, Vec3* out)
{
    bool found = false;
    double largest = 0.0;
    Vec3 best;
    for (const Tri& t : tris) {
        const Vec3 a = t.at[1] - t.at[0];
        const Vec3 b = t.at[2] - t.at[0];
        const double au = t.uv[1].x - t.uv[0].x, av = t.uv[1].y - t.uv[0].y;
        const double bu = t.uv[2].x - t.uv[0].x, bv = t.uv[2].y - t.uv[0].y;
        const double det = au * bv - bu * av;
        const double most = std::max({std::fabs(au), std::fabs(av), std::fabs(bu), std::fabs(bv)});
        const double area = length(t.front);
        if ((found && area <= largest) || !std::isfinite(det) || most <= 1e-9 || std::fabs(det) <= 1e-6 * most * most)
            continue;
        const Vec3 up = scale(addScaled(scale(b, au), a, -bu), 1.0 / det);
        if (length(up) > 0.0) {
            best = up;
            largest = area;
            found = true;
        }
    }
    if (found)
        *out = best;
    return found;
}

std::optional<Face> extractFaceFromTris(uint16_t part, const QVector<Tri>& tris, const Tag& tag, bool level, QString* refusal)
{
    const auto refuse = [refusal](const char* why) -> std::optional<Face> {
        if (refusal)
            *refusal = QLatin1String(why);
        return std::nullopt;
    };

    double twice = 0.0;
    Vec3 sum;
    for (const Tri& t : tris) {
        twice += length(t.front);
        sum = sum + t.front;
    }
    if (tris.isEmpty() || !(twice > 0.0))
        return refuse("unpainted");
    if (length(sum) < twice / 2.0)
        return refuse("bent");

    const Vec3 front = scale(sum, 1.0 / length(sum));
    const Vec3 from = tris[0].at[0];
    double low = 0.0, high = 0.0;
    spanTris(tris, from, front, &low, &high);
    if ((high - low) / 2.0 > kFlatFt)
        return refuse("bent");
    for (const Tri& t : tris)
        if (dot(t.front, front) < 0.0)
            return refuse("bent");

    Vec3 a, b;
    axesIn(front, &a, &b);
    QVector<Vec2> projected;
    projected.reserve(tris.size() * 3);
    for (const Tri& t : tris)
        for (const Vec3& p : t.at) {
            const Vec3 d = p - from;
            projected.append({dot(d, a), dot(d, b)});
        }
    const QVector<Vec2> outline = outlineOf(std::move(projected));
    bool hasBest = false;
    double bestArea = 0.0;
    Vec3 along;
    for (int i = 0; i < outline.size(); ++i) {
        const Vec2& p = outline[i];
        const Vec2& q = outline[(i + 1) % outline.size()];
        Vec3 e = scale(a, q.x - p.x) + scale(b, q.y - p.y);
        const double len = length(e);
        if (!(len > 1e-6))
            continue;
        e = scale(e, 1.0 / len);
        double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        spanIn(outline, a, b, e, &x0, &x1);
        spanIn(outline, a, b, cross(e, front), &y0, &y1);
        const double area = (x1 - x0) * (y1 - y0);
        if (!hasBest || area < bestArea * (1.0 - 1e-9)) {
            hasBest = true;
            bestArea = area;
            along = e;
        }
    }
    if (!hasBest || twice / 2.0 < kFills * bestArea)
        return refuse("outline");

    const double levelCos = std::cos(kLevelDegrees * kPi / 180.0);
    if (level && front.z < levelCos)
        return refuse("tilted");

    Vec3 wish;
    bool hasWish = false;
    Vec3 texUp;
    if (textureUp(tris, &texUp)) {
        const Vec3 proj = addScaled(texUp, front, -dot(texUp, front));
        const double len = length(proj);
        if (len > 1e-9) {
            wish = scale(proj, 1.0 / len);
            hasWish = true;
        }
    }
    if (!hasWish)
        wish = std::fabs(front.z) >= levelCos ? Vec3{0.0, 1.0, 0.0} : Vec3{0.0, 0.0, 1.0};

    const Vec3 across = cross(along, front);
    Vec3 up = along;
    for (const Vec3& cand : {scale(along, -1.0), across, scale(across, -1.0)})
        if (dot(cand, wish) > dot(up, wish) + 1e-9)
            up = cand;
    const Vec3 right = cross(up, front);

    double x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    spanTris(tris, from, right, &x0, &x1);
    spanTris(tris, from, up, &y0, &y1);
    const Vec3 middle = addScaled(addScaled(addScaled(from, right, (x0 + x1) / 2.0), up, (y0 + y1) / 2.0), front, (low + high) / 2.0);

    Face f;
    f.part = part;
    f.tag = tag;
    f.level = level;
    f.widthFt = float(x1 - x0);
    f.heightFt = float(y1 - y0);
    const auto clean = [](double d) { return d == 0.0 ? 0.0 : d; };
    f.toShip[0] = clean(right.x);  f.toShip[1] = clean(up.x);  f.toShip[2] = clean(front.x);  f.toShip[3] = clean(middle.x);
    f.toShip[4] = clean(right.y);  f.toShip[5] = clean(up.y);  f.toShip[6] = clean(front.y);  f.toShip[7] = clean(middle.y);
    f.toShip[8] = clean(right.z);  f.toShip[9] = clean(up.z);  f.toShip[10] = clean(front.z); f.toShip[11] = clean(middle.z);
    f.toShip[12] = 0.0;            f.toShip[13] = 0.0;         f.toShip[14] = 0.0;            f.toShip[15] = 1.0;
    return f;
}

// The face of a part that may have a frame, a housing or a foot in the same piece. A part that is one face as a whole is that face.
// Otherwise its unpainted triangles are the screen, when there are painted ones around them; the word is still the whole part's.
std::optional<Face> framedFaceFromTris(uint16_t part, const QVector<Tri>& tris, const Tag& tag, bool level, QString* refusal)
{
    std::optional<Face> face = extractFaceFromTris(part, tris, tag, level, refusal);
    if (face)
        return face;

    QVector<Tri> screen;
    for (const Tri& t : tris)
        if (!t.isPainted)
            screen.append(t);
    if (screen.isEmpty() || screen.size() == tris.size())
        return std::nullopt;
    face = extractFaceFromTris(part, screen, tag, level, nullptr);
    if (!face || face->widthFt < kSmallestFt || face->heightFt < kSmallestFt)
        return std::nullopt;
    if (refusal)
        refusal->clear();
    return face;
}

template <class Each> bool readPackedWithGroup(const QByteArray& packed, PackedPart* part, QString* groupOut, Each&& each)
{
    if (part)
        *part = PackedPart{};
    if (groupOut)
        groupOut->clear();

    QDataStream in(packed);
    in.setVersion(QDataStream::Qt_4_1);
    quint8 type = 0, bits = 0, version = 0;
    in >> type;
    if (in.status() != QDataStream::Ok || (type != 1 && type != 4))
        return false;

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
    const bool isOmitted = (bits & 0x04) != 0;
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
        if (groupOut)
            *groupOut = group;
    }
    if (in.status() != QDataStream::Ok)
        return false;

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
            if (in.skipRawData(1) != 1)
                return false;
        }
        quint8 texIndex = 0;
        if (has & 0x02) {
            in >> texIndex;
            if (in.status() != QDataStream::Ok)
                return false;
        }
        float opacity = 1.f;
        if (has & 0x04) {
            in >> opacity;
            if (in.status() != QDataStream::Ok)
                return false;
        }
        const int after = (has & 0x08 ? 11 : 0) + (has & 0x10 ? 4 : 0) + (has & 0x20 ? 4 : 0) + (has & 0x40 ? 4 : 0) + (has & 0x80 ? 1 : 0);
        if (after && in.skipRawData(after) != after)
            return false;

        quint32 count = faceType;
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

} // namespace

void Face::displayFrame(double out[16]) const
{
    if (level) {
        std::memset(out, 0, 16 * sizeof(double));
        out[0] = out[5] = out[10] = out[15] = 1.0;
        out[3] = toShip[3];
        out[7] = toShip[7];
        out[11] = toShip[11];
    } else {
        std::memcpy(out, toShip, 16 * sizeof(double));
    }
}

void Face::displaySides(float* width, float* height) const
{
    const bool turned = level && std::fabs(toShip[0]) < std::fabs(toShip[4]);
    *width = turned ? heightFt : widthFt;
    *height = turned ? widthFt : heightFt;
}

std::optional<Face> faceOfPacked(uint16_t part, const QByteArray& packed, const Tag& tag, bool level, QString* refusal)
{
    if (refusal)
        refusal->clear();

    PackedPart pp;
    QVector<Tri> tris;
    const bool ok = readPacked(packed, &pp, [&tris](const PackedCorner c[3], float opacity) {
        if (!(opacity > 0.f))
            return;
        Tri t;
        for (int i = 0; i < 3; ++i) {
            t.at[i] = {c[i].at[0], c[i].at[1], c[i].at[2]};
            t.uv[i] = {double(c[i].uv[0]), double(c[i].uv[1])};
        }
        // Game winding is clockwise seen from outside (glFrontFace(GL_CW)).
        t.front = cross(t.at[2] - t.at[0], t.at[1] - t.at[0]);
        t.isPainted = c[0].isPainted;
        const double len = length(t.front);
        if (len > 0.0 && std::isfinite(len))
            tris.append(t);
    });
    if (!ok || pp.type != 1) {
        if (refusal)
            *refusal = QLatin1String("other");
        return std::nullopt;
    }
    if (pp.isOmitted)
        return std::nullopt;

    return framedFaceFromTris(part, tris, tag, level, refusal);
}

bool facesInBuilding(const QVector<QByteArray>& packedParts, const QHash<QString, bool>& kinds, QVector<Face>* out)
{
    if (!out)
        return false;
    out->clear();

    for (int i = 0; i < packedParts.size() && i <= 0xFFFF; ++i) {
        PackedPart pp;
        QString group;
        QVector<Tri> tris;
        const bool ok = readPackedWithGroup(packedParts.at(i), &pp, &group, [&tris](const PackedCorner c[3], float opacity) {
            if (!(opacity > 0.f))
                return;
            Tri t;
            for (int k = 0; k < 3; ++k) {
                t.at[k] = {c[k].at[0], c[k].at[1], c[k].at[2]};
                t.uv[k] = {double(c[k].uv[0]), double(c[k].uv[1])};
            }
            // Game winding is clockwise seen from outside (glFrontFace(GL_CW)).
            t.front = cross(t.at[2] - t.at[0], t.at[1] - t.at[0]);
            t.isPainted = c[0].isPainted;
            const double len = length(t.front);
            if (len > 0.0 && std::isfinite(len))
                tris.append(t);
        });
        if (!ok || (pp.type != 1 && pp.type != 4) || pp.isOmitted)
            continue;
        if (!mayHaveDisplayTag(group))
            continue;
        QString refusal;
        const std::optional<Tag> tag = parseTag(group, kinds, &refusal);
        if (!tag)
            continue;
        bool isLevel = tag->up;
        if (!isLevel) {
            if (!tag->pack.isEmpty()) {
                const mods::DisplayDef* def = nullptr;
                if (mods::resolveDisplayPackKind(tag->pack.toStdString(), tag->kind.toStdString(), def) && def)
                    isLevel = mods::isDisplayPackHologram(*def);
                else
                    isLevel = kinds.value(tag->pack + QLatin1Char(':') + tag->kind, kinds.value(tag->kind, false));
            } else {
                isLevel = kinds.value(tag->kind, false);
            }
        }
        const std::optional<Face> face = framedFaceFromTris(uint16_t(i), tris, *tag, isLevel, &refusal);
        if (face)
            out->append(*face);
    }

    return !out->isEmpty();
}

} // namespace ship
