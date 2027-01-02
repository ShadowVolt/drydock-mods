// SPDX-License-Identifier: MIT
// Tags, faces, ships, contacts, events.
#include "check.h"
#include "core/binding.h"
#include "core/coffsymbols.h"
#include "game/calls.h"
#include "game/contacts.h"
#include "game/crew.h"
#include "game/design.h"
#include "game/events.h"
#include "game/faces.h"
#include "game/hull.h"
#include "game/names.h"
#include "game/ship.h"
#include "game/tags.h"

#include <QColor>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

struct P3
{
    double x = 0, y = 0, z = 0;
};
P3 sub(const P3& a, const P3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
P3 cross(const P3& a, const P3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double len(const P3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
double dist(const P3& a, const P3& b) { return len(sub(a, b)); }

P3 applyPoint(const double m[16], const P3& p)
{
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7], m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

// Writes one AuScPart::Pack blob (type 1 = Part_Mesh, type 4 = Part_Hull, version 0x11) of quads given CCW from front; the last `painted` of them have a paint colour.
QByteArray packQuads(quint8 partType, quint8 bits, const QVector<QPair<std::array<P3, 4>, float>>& quads, const QString& group = QString(), int painted = 0)
{
    QByteArray ba;
    QDataStream out(&ba, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_4_1);
    out << partType;
    out << quint8(0xf0 | (bits & 0x0f)) << quint8(0x11);
    out << quint32(0) << QString() << group;
    out << quint32(quads.size());
    int at = 0;
    for (const auto& q : quads) {
        const auto& c = q.first;
        const float opacity = q.second;
        const P3 nRaw = cross(sub(c[1], c[0]), sub(c[2], c[0]));
        const double nl = len(nRaw);
        const P3 n = nl > 0 ? P3{nRaw.x / nl, nRaw.y / nl, nRaw.z / nl} : P3{0, 0, 1};
        const bool isPainted = at++ >= quads.size() - painted;
        const quint8 has = (opacity != 1.f ? 0x04 : 0x00) | (isPainted ? 0x08 : 0x00);
        out << quint8(2) << has; // quad
        if (has & 0x04)
            out << opacity;
        if (has & 0x08)
            out << QColor(40, 44, 52);
        static const float uv[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
        static const int order[6] = {0, 3, 2, 2, 1, 0}; // stored CW seen from front
        for (int idx : order)
            out << c[idx].x << c[idx].y << c[idx].z << uv[idx][0] << uv[idx][1] << n.x << n.y << n.z << quint8(0);
    }
    return ba;
}

ship::ShipCopy copyFromJson(const QJsonObject& base, const QJsonObject& over)
{
    ship::ShipCopy c;
    const auto stateOf = [&](const QJsonObject& src, OsmShipState* s) {
        if (src.contains(QStringLiteral("has")))
            s->has = uint32_t(src.value(QStringLiteral("has")).toDouble());
        if (src.contains(QStringLiteral("alert")))
            s->alert = uint32_t(src.value(QStringLiteral("alert")).toDouble());
        if (src.contains(QStringLiteral("on")))
            s->on = uint32_t(src.value(QStringLiteral("on")).toDouble());
        if (src.contains(QStringLiteral("fitted")))
            s->fitted = uint32_t(src.value(QStringLiteral("fitted")).toDouble());
        if (src.contains(QStringLiteral("structure")))
            s->structure = float(src.value(QStringLiteral("structure")).toDouble());
        if (src.contains(QStringLiteral("worst_system")))
            s->worst_system = float(src.value(QStringLiteral("worst_system")).toDouble());
        if (src.contains(QStringLiteral("fuel")))
            s->fuel = float(src.value(QStringLiteral("fuel")).toDouble());
        if (src.contains(QStringLiteral("capacitor")))
            s->capacitor = float(src.value(QStringLiteral("capacitor")).toDouble());
        if (src.contains(QStringLiteral("shields"))) {
            const QJsonArray arr = src.value(QStringLiteral("shields")).toArray();
            for (int i = 0; i < 6 && i < arr.size(); ++i)
                s->shields[i] = float(arr.at(i).toDouble());
        }
        if (src.contains(QStringLiteral("sensor_range_ft")))
            s->sensor_range_ft = float(src.value(QStringLiteral("sensor_range_ft")).toDouble());
        if (src.contains(QStringLiteral("speed_fps")))
            s->speed_fps = float(src.value(QStringLiteral("speed_fps")).toDouble());
        if (src.contains(QStringLiteral("name")))
            ship::putText(s->name, src.value(QStringLiteral("name")).toString());
        if (src.contains(QStringLiteral("design")))
            ship::putText(s->design, src.value(QStringLiteral("design")).toString());
        if (src.contains(QStringLiteral("incoming_missiles")))
            s->incoming_missiles = uint32_t(src.value(QStringLiteral("incoming_missiles")).toDouble());
    };
    c.state.size = sizeof c.state;
    stateOf(base.value(QStringLiteral("state")).toObject(), &c.state);
    stateOf(over.value(QStringLiteral("state")).toObject(), &c.state);
    if (over.contains(QStringLiteral("impact"))) {
        const QJsonObject imp = over.value(QStringLiteral("impact")).toObject();
        ship::Impact i;
        const QJsonArray at = imp.value(QStringLiteral("at")).toArray();
        for (int k = 0; k < 3 && k < at.size(); ++k)
            i.at[k] = float(at.at(k).toDouble());
        i.shield = imp.value(QStringLiteral("shield")).toBool();
        i.severity = float(imp.value(QStringLiteral("severity")).toDouble());
        c.impacts.append(i);
    }
    c.source = uint32_t((over.contains(QStringLiteral("source")) ? over : base).value(QStringLiteral("source")).toDouble());

    const QJsonArray sysArr = (over.contains(QStringLiteral("systems")) ? over : base).value(QStringLiteral("systems")).toArray();
    for (const QJsonValue& v : sysArr) {
        const QJsonObject o = v.toObject();
        OsmSystem s = {};
        s.kind = uint32_t(o.value(QStringLiteral("kind")).toDouble());
        s.part = uint32_t(o.value(QStringLiteral("part")).toDouble());
        s.left = float(o.value(QStringLiteral("left")).toDouble());
        c.systems.append(s);
    }
    const QJsonArray conArr = (over.contains(QStringLiteral("contacts")) ? over : base).value(QStringLiteral("contacts")).toArray();
    for (const QJsonValue& v : conArr) {
        const QJsonObject o = v.toObject();
        OsmContact k = {};
        k.id = uint32_t(o.value(QStringLiteral("id")).toDouble());
        k.kind = uint32_t(o.value(QStringLiteral("kind")).toDouble());
        k.stance = uint32_t(o.value(QStringLiteral("stance")).toDouble());
        k.flags = uint32_t(o.value(QStringLiteral("flags")).toDouble());
        const QJsonArray at = o.value(QStringLiteral("at")).toArray();
        for (int i = 0; i < 3 && i < at.size(); ++i)
            k.at[i] = float(at.at(i).toDouble());
        ship::putText(k.name, o.value(QStringLiteral("name")).toString());
        ship::putText(k.line, o.value(QStringLiteral("line")).toString());
        c.contacts.append(k);
    }
    return c;
}

bool sameEvents(const QVector<OsmEvent>& got, const QJsonArray& want)
{
    if (got.size() != want.size())
        return false;
    for (int i = 0; i < got.size(); ++i) {
        const OsmEvent& g = got[i];
        const QJsonObject w = want.at(i).toObject();
        if (g.kind != uint32_t(w.value(QStringLiteral("kind")).toDouble()))
            return false;
        if (g.side != uint32_t(w.value(QStringLiteral("side")).toDouble()))
            return false;
        if (g.system != uint32_t(w.value(QStringLiteral("system")).toDouble()))
            return false;
        if (g.part != uint32_t(w.value(QStringLiteral("part")).toDouble()))
            return false;
        if (g.contact != uint32_t(w.value(QStringLiteral("contact")).toDouble()))
            return false;
        if (std::fabs(double(g.value) - w.value(QStringLiteral("value")).toDouble()) > 1e-4)
            return false;
        if (w.contains(QStringLiteral("flags")) && g.flags != uint32_t(w.value(QStringLiteral("flags")).toDouble()))
            return false;
        if (w.contains(QStringLiteral("severity")) && std::fabs(double(g.severity) - w.value(QStringLiteral("severity")).toDouble()) > 1e-4)
            return false;
        if (w.contains(QStringLiteral("at"))) {
            const QJsonArray at = w.value(QStringLiteral("at")).toArray();
            for (int k = 0; k < 3 && k < at.size(); ++k)
                if (std::fabs(double(g.at[k]) - at.at(k).toDouble()) > 1e-4)
                    return false;
        }
    }
    return true;
}

#ifdef _WIN32
QByteArray readClientFile(const char* version)
{
    const QByteArray dir = qgetenv("CLIENT_COPIES");
    if (dir.isEmpty())
        throw std::runtime_error("CLIENT_COPIES is not set");
    QFile f(QDir(QString::fromLocal8Bit(dir)).filePath(QStringLiteral("live-OpenShores-%1.exe").arg(QLatin1String(version))));
    if (!f.open(QIODevice::ReadOnly))
        throw std::runtime_error("can't read saved client " + std::string(version));
    return f.readAll();
}

QByteArray mapPe(const QByteArray& exe)
{
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe.constData());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe.constData() + dos->e_lfanew);
    QByteArray image(int(nt->OptionalHeader.SizeOfImage), '\0');
    const int hdr = std::min(int(nt->OptionalHeader.SizeOfHeaders), exe.size());
    std::memcpy(image.data(), exe.constData(), size_t(hdr));
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const quint32 va = sec[i].VirtualAddress;
        const quint32 raw = sec[i].PointerToRawData;
        const quint32 size = std::min(sec[i].SizeOfRawData, sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData);
        if (raw < quint32(exe.size()) && va < quint32(image.size())) {
            const quint32 n = std::min({size, quint32(exe.size()) - raw, quint32(image.size()) - va});
            std::memcpy(image.data() + va, exe.constData() + raw, n);
        }
    }
    quint8* mem = reinterpret_cast<quint8*>(image.data());
    const quint64 moved = quint64(reinterpret_cast<quintptr>(mem)) - nt->OptionalHeader.ImageBase;
    const IMAGE_DATA_DIRECTORY rel = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    for (quint32 o = 0; o + 8 <= rel.Size && rel.VirtualAddress + o + 8 <= quint32(image.size());) {
        const auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(mem + rel.VirtualAddress + o);
        if (block->SizeOfBlock < 8)
            break;
        const auto* entry = reinterpret_cast<const quint16*>(block + 1);
        for (quint32 k = 0; k < (block->SizeOfBlock - 8) / 2; ++k) {
            if ((entry[k] >> 12) == IMAGE_REL_BASED_DIR64) {
                const quint32 at = block->VirtualAddress + (entry[k] & 0xfffu);
                if (at + 8 <= quint32(image.size())) {
                    quint64 v = 0;
                    std::memcpy(&v, mem + at, 8);
                    v += moved;
                    std::memcpy(mem + at, &v, 8);
                }
            }
        }
        o += block->SizeOfBlock;
    }
    return image;
}
#endif

} // namespace

TEST(tags_read_as_in_cases)
{
    const QJsonObject root = check::cases("tags");
    ship::Kinds kinds;
    const QJsonObject kindsObj = root.value(QStringLiteral("kinds")).toObject();
    for (auto it = kindsObj.begin(); it != kindsObj.end(); ++it)
        kinds.insert(it.key(), it.value().toString() == QLatin1String("hologram"));
    CHECK(kinds.size() == 7);
    // API 1.2 shared-cases vector #osm1-dd-navmap-* uses the displays mod's short tag_id.
    kinds.insert(QStringLiteral("dd:navmap"), true);

    const QJsonArray list = root.value(QStringLiteral("cases")).toArray();
    CHECK(!list.isEmpty());
    for (const QJsonValue& v : list) {
        const QJsonObject c = v.toObject();
        const QString group = c.value(QStringLiteral("group")).toString();
        const ship::AllTags all = ship::parseAllTags(group, kinds);
        if (c.contains(QStringLiteral("refused"))) {
            CHECK(ship::mayHaveTag(group));
            CHECK(!all.display.has_value());
            CHECK(all.displayRefusal == c.value(QStringLiteral("refused")).toString());
        } else if (c.value(QStringLiteral("tag")).isNull()) {
            CHECK(!all.display.has_value());
        } else {
            const QJsonObject want = c.value(QStringLiteral("tag")).toObject();
            CHECK(ship::mayHaveTag(group));
            CHECK(all.display.has_value());
            if (all.display) {
                CHECK(all.display->kind == want.value(QStringLiteral("kind")).toString());
                CHECK(all.display->look == want.value(QStringLiteral("look")).toInt());
                CHECK(all.display->high == want.value(QStringLiteral("high")).toBool());
                CHECK(all.display->scale100 == want.value(QStringLiteral("scale_100")).toInt());
                CHECK(all.display->up == want.value(QStringLiteral("up")).toBool());
            }
        }
        if (c.contains(QStringLiteral("anim"))) {
            if (c.value(QStringLiteral("anim")).isNull()) {
                CHECK(!all.anim.has_value());
            } else {
                const QJsonObject a = c.value(QStringLiteral("anim")).toObject();
                CHECK(all.anim.has_value());
                if (all.anim) {
                    CHECK(all.anim->motion == a.value(QStringLiteral("motion")).toString());
                    CHECK(all.anim->axis == a.value(QStringLiteral("axis")).toString());
                    CHECK(all.anim->speed10 == a.value(QStringLiteral("speed_10")).toInt());
                    CHECK(all.anim->range10 == a.value(QStringLiteral("range_10")).toInt());
                    CHECK(all.anim->trigger == a.value(QStringLiteral("trigger")).toString());
                    CHECK(all.anim->pivot == a.value(QStringLiteral("pivot")).toString());
                }
            }
        }
        if (c.contains(QStringLiteral("light"))) {
            const QJsonObject l = c.value(QStringLiteral("light")).toObject();
            CHECK(all.light.has_value());
            if (all.light) {
                CHECK(all.light->rgbHex == l.value(QStringLiteral("rgb_hex")).toString());
                CHECK(all.light->rangeFt == l.value(QStringLiteral("range_ft")).toInt());
                CHECK(all.light->behavior == l.value(QStringLiteral("behavior")).toString());
            }
        }
        if (c.contains(QStringLiteral("model"))) {
            const QJsonObject m = c.value(QStringLiteral("model")).toObject();
            CHECK(all.model.has_value());
            if (all.model) {
                CHECK(all.model->pack == m.value(QStringLiteral("pack")).toString());
                CHECK(all.model->id == m.value(QStringLiteral("id")).toString());
                CHECK(all.model->trigger == m.value(QStringLiteral("trigger")).toString());
            }
        }
    }
}

TEST(faces_good_ones_have_size_and_matrix)
{
    ship::Tag tag;
    tag.kind = QStringLiteral("status");
    QString why;

    // Bow wall seen from aft: starboard (+x) is right, z is up, front points aft (-y).
    const QByteArray wall = packQuads(1, 0, {{{{{-3.0, 90.0, 4.0}, {5.0, 90.0, 4.0}, {5.0, 90.0, 8.0}, {-3.0, 90.0, 8.0}}}, 1.f}});
    const std::optional<ship::Face> wf = ship::faceOfPacked(10, wall, tag, false, &why);
    CHECK(wf.has_value() && why.isEmpty());
    if (wf) {
        CHECK(std::fabs(wf->widthFt - 8.f) < 1e-4f && std::fabs(wf->heightFt - 4.f) < 1e-4f && !wf->level);
        CHECK(dist(applyPoint(wf->toShip, {4.0, 2.0, 0.5}), {5.0, 89.5, 8.0}) < 1e-6);
        float w = 0, h = 0;
        wf->displaySides(&w, &h);
        CHECK(std::fabs(w - 8.f) < 1e-4f && std::fabs(h - 4.f) < 1e-4f);
    }

    // Floor pad, texture up to port (-x), so displaySides swaps to ship's axes.
    const QByteArray pad = packQuads(1, 0, {{{{{2.0, 57.0, 1.0}, {2.0, 63.0, 1.0}, {-1.0, 63.0, 1.0}, {-1.0, 57.0, 1.0}}}, 1.f}});
    const std::optional<ship::Face> pf = ship::faceOfPacked(11, pad, tag, true, &why);
    CHECK(pf.has_value() && why.isEmpty());
    if (pf) {
        CHECK(std::fabs(pf->widthFt - 6.f) < 1e-4f && std::fabs(pf->heightFt - 3.f) < 1e-4f && pf->level);
        CHECK(dist(applyPoint(pf->toShip, {3.0, 1.5, 0.0}), {-1.0, 63.0, 1.0}) < 1e-6);
        double df[16];
        pf->displayFrame(df);
        CHECK(df[0] == 1.0 && df[5] == 1.0 && df[10] == 1.0 && std::fabs(df[3] - 0.5) < 1e-6 && std::fabs(df[7] - 60.0) < 1e-6);
        float w = 0, h = 0;
        pf->displaySides(&w, &h);
        CHECK(std::fabs(w - 3.f) < 1e-4f && std::fabs(h - 6.f) < 1e-4f);
    }

    // Clear side + opaque top counts as a valid pad.
    const std::array<P3, 4> top = {{{0.0, 0.0, 1.0}, {2.0, 0.0, 1.0}, {2.0, 2.0, 1.0}, {0.0, 2.0, 1.0}}};
    const std::array<P3, 4> side = {{{0.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {2.0, 0.0, 1.0}, {0.0, 0.0, 1.0}}};
    CHECK(ship::faceOfPacked(12, packQuads(1, 0, {{top, 1.f}, {side, 0.f}}), tag, true, &why).has_value());

    // Omitted part returns nullopt with no refusal word.
    CHECK(!ship::faceOfPacked(13, packQuads(1, 0x04, {{top, 1.f}}), tag, true, &why).has_value() && why.isEmpty());
}

TEST(faces_unpainted_screen_in_a_painted_housing)
{
    ship::Tag tag;
    tag.kind = QStringLiteral("status");
    QString why;
    // A 4 x 2 ft screen facing aft, in a housing 0.5 ft deep: its back, top and bottom, and a border in the screen's own plane.
    const std::array<P3, 4> screen = {{{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 0.0, 2.0}, {0.0, 0.0, 2.0}}};
    const std::array<P3, 4> back = {{{4.0, 0.5, 0.0}, {0.0, 0.5, 0.0}, {0.0, 0.5, 2.0}, {4.0, 0.5, 2.0}}};
    const std::array<P3, 4> top = {{{0.0, 0.0, 2.0}, {4.0, 0.0, 2.0}, {4.0, 0.5, 2.0}, {0.0, 0.5, 2.0}}};
    const std::array<P3, 4> bottom = {{{0.0, 0.5, 0.0}, {4.0, 0.5, 0.0}, {4.0, 0.0, 0.0}, {0.0, 0.0, 0.0}}};
    const std::array<P3, 4> border = {{{0.0, 0.0, 2.0}, {4.0, 0.0, 2.0}, {4.0, 0.0, 2.5}, {0.0, 0.0, 2.5}}};

    const std::optional<ship::Face> f = ship::faceOfPacked(1, packQuads(1, 0, {{screen, 1.f}, {back, 1.f}, {top, 1.f}, {bottom, 1.f}}, QString(), 3), tag, false, &why);
    CHECK(f.has_value() && why.isEmpty());
    if (f) {
        CHECK(std::fabs(f->widthFt - 4.f) < 1e-4f && std::fabs(f->heightFt - 2.f) < 1e-4f);
        CHECK(dist(applyPoint(f->toShip, {0.0, 0.0, 0.0}), {2.0, 0.0, 1.0}) < 1e-6);
    }

    // As before: without paint, or with nothing but paint, the piece counts as a whole.
    CHECK(!ship::faceOfPacked(2, packQuads(1, 0, {{screen, 1.f}, {back, 1.f}, {top, 1.f}, {bottom, 1.f}}), tag, false, &why).has_value() && why == QLatin1String("bent"));
    CHECK(!ship::faceOfPacked(3, packQuads(1, 0, {{screen, 1.f}, {back, 1.f}, {top, 1.f}, {bottom, 1.f}}, QString(), 4), tag, false, &why).has_value() && why == QLatin1String("bent"));
    CHECK(ship::faceOfPacked(4, packQuads(1, 0, {{screen, 1.f}}, QString(), 1), tag, false, &why).has_value() && why.isEmpty());
    // A flat piece with a painted border is one face with its border, as before.
    const std::optional<ship::Face> whole = ship::faceOfPacked(5, packQuads(1, 0, {{screen, 1.f}, {border, 1.f}}, QString(), 1), tag, false, &why);
    CHECK(whole.has_value() && std::fabs(whole->heightFt - 2.5f) < 1e-4f);
    // The screen's own fault is still one, under the whole piece's word; a tilted hologram stays refused.
    CHECK(!ship::faceOfPacked(6, packQuads(1, 0, {{screen, 1.f}, {top, 1.f}, {back, 1.f}}, QString(), 1), tag, false, &why).has_value() && why == QLatin1String("bent"));
    CHECK(!ship::faceOfPacked(7, packQuads(1, 0, {{screen, 1.f}, {back, 1.f}, {top, 1.f}}, QString(), 2), tag, true, &why).has_value() && why == QLatin1String("bent"));
    // A level screen on a painted foot, for a hologram, and without a place for the word.
    const std::array<P3, 4> pad = {{{0.0, 0.0, 1.0}, {3.0, 0.0, 1.0}, {3.0, 2.0, 1.0}, {0.0, 2.0, 1.0}}};
    const std::array<P3, 4> foot = {{{0.0, 0.0, 0.0}, {3.0, 0.0, 0.0}, {3.0, 0.0, 1.0}, {0.0, 0.0, 1.0}}};
    CHECK(ship::faceOfPacked(8, packQuads(1, 0, {{pad, 1.f}, {foot, 1.f}}, QString(), 1), tag, true, nullptr).has_value());
    // A flat L with one leg painted: the other leg is the screen.
    const std::array<P3, 4> leg = {{{0.0, 0.0, 2.0}, {1.0, 0.0, 2.0}, {1.0, 0.0, 5.0}, {0.0, 0.0, 5.0}}};
    CHECK(ship::faceOfPacked(9, packQuads(1, 0, {{screen, 1.f}, {leg, 1.f}}, QString(), 1), tag, false, &why).has_value() && why.isEmpty());
    // A sliver that was left unpainted isn't a screen.
    const std::array<P3, 4> sliver = {{{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 0.0, 0.01}, {0.0, 0.0, 0.01}}};
    CHECK(!ship::faceOfPacked(10, packQuads(1, 0, {{sliver, 1.f}, {back, 1.f}, {top, 1.f}}, QString(), 2), tag, false, &why).has_value() && why == QLatin1String("bent"));

    // The same in a building.
    ship::Kinds kinds;
    kinds.insert(QStringLiteral("status"), false);
    QVector<ship::Face> faces;
    CHECK(ship::facesInBuilding({packQuads(4, 0, {{screen, 1.f}, {back, 1.f}, {top, 1.f}, {bottom, 1.f}}, QStringLiteral("Lobby #osd1-status"), 3)}, kinds, &faces));
    CHECK(faces.size() == 1 && std::fabs(faces[0].heightFt - 2.f) < 1e-4f);
}

TEST(faces_wrong_ones_are_refused_by_name)
{
    ship::Tag tag;
    tag.kind = QStringLiteral("sensmap");
    QString why;

    // Tilted 3 degrees off level.
    const QByteArray tilted = packQuads(1, 0, {{{{{0.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {2.0, 2.0, 2.0 * 0.0524}, {0.0, 2.0, 2.0 * 0.0524}}}, 1.f}});
    CHECK(!ship::faceOfPacked(1, tilted, tag, true, &why).has_value() && why == QLatin1String("tilted"));
    CHECK(ship::faceOfPacked(1, tilted, tag, false, &why).has_value());

    // Bent (corner lifted 0.1 ft).
    const QByteArray bent = packQuads(1, 0, {{{{{0.0, 0.0, 0.0}, {2.0, 0.0, 0.0}, {2.0, 2.0, 0.1}, {0.0, 2.0, 0.0}}}, 1.f}});
    CHECK(!ship::faceOfPacked(2, bent, tag, false, &why).has_value() && why == QLatin1String("bent"));

    // L-shaped outline.
    const std::array<P3, 4> leg1 = {{{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 1.0, 0.0}, {0.0, 1.0, 0.0}}};
    const std::array<P3, 4> leg2 = {{{0.0, 1.0, 0.0}, {1.0, 1.0, 0.0}, {1.0, 4.0, 0.0}, {0.0, 4.0, 0.0}}};
    CHECK(!ship::faceOfPacked(3, packQuads(1, 0, {{leg1, 1.f}, {leg2, 1.f}}), tag, false, &why).has_value() && why == QLatin1String("outline"));

    // Unpainted (0 opacity).
    CHECK(!ship::faceOfPacked(4, packQuads(1, 0, {{{{{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}, {0.0, 1.0, 0.0}}}, 0.f}}), tag, false, &why).has_value() && why == QLatin1String("unpainted"));

    // Wrong part type (Part_Hull = 4).
    CHECK(!ship::faceOfPacked(5, packQuads(4, 0, {{{{{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}, {0.0, 1.0, 0.0}}}, 1.f}}), tag, false, &why).has_value() && why == QLatin1String("other"));
}

TEST(events_as_in_cases)
{
    const auto v10Only = [](const QVector<OsmEvent>& all) {
        QVector<OsmEvent> out;
        for (const OsmEvent& e : all)
            if (e.kind <= 12)
                out.append(e);
        return out;
    };
    const QJsonObject root = check::cases("events");
    const QJsonObject base = root.value(QStringLiteral("base")).toObject();
    const QJsonArray list = root.value(QStringLiteral("cases")).toArray();
    CHECK(!list.isEmpty());
    for (const QJsonValue& v : list) {
        const QJsonObject c = v.toObject();
        const ship::ShipCopy before = copyFromJson(base, c.value(QStringLiteral("before")).toObject());
        const ship::ShipCopy after = copyFromJson(base, c.value(QStringLiteral("after")).toObject());
        CHECK(sameEvents(v10Only(ship::eventsBetween(before, after)), c.value(QStringLiteral("events")).toArray()));
        if (c.contains(QStringLiteral("back")))
            CHECK(sameEvents(v10Only(ship::eventsBetween(after, before)), c.value(QStringLiteral("back")).toArray()));
    }
    const QJsonArray v11List = root.value(QStringLiteral("v11_cases")).toArray();
    for (const QJsonValue& v : v11List) {
        const QJsonObject c = v.toObject();
        const ship::ShipCopy before = copyFromJson(base, c.value(QStringLiteral("before")).toObject());
        const ship::ShipCopy after = copyFromJson(base, c.value(QStringLiteral("after")).toObject());
        CHECK(sameEvents(ship::eventsBetween(before, after), c.value(QStringLiteral("events")).toArray()));
    }
}

#ifdef _WIN32
TEST(every_function_is_in_both_clients)
{
    if (qgetenv("CLIENT_COPIES").trimmed().isEmpty()) {
        std::printf("SKIP every_function_is_in_both_clients: CLIENT_COPIES unset\n");
        return;
    }
    for (const char* version : {"2.0.9", "2.0.9.1"}) {
        const QByteArray exe = readClientFile(version);
        const QByteArray image = mapPe(exe);
        Binding b;
        QString why;
        CHECK(b.bindImage(exe, reinterpret_cast<quintptr>(image.constData()), &why));
        CHECK(b.unknown().isEmpty());
        for (const char* name : names::kAll)
            CHECK(b.fn(name) != 0);
        for (const names::Entry& e : names::kEntries)
            CHECK(b.slotOf(e.table, e.function) >= 0);
        CHECK(ship::missing(b).isEmpty());
        // API 1.1 live engine hook targets and offsets.
        CHECK(b.fn(game::kInitializeGL) != 0);
        CHECK(b.fn(game::kGetRenderLightsRecursive) != 0);
        CHECK(b.fn(game::kInteriorAmbientLight) != 0);
        CHECK(b.fn(game::kRenderAudioSources) != 0);
        CHECK(b.fn(game::kCreateDeviceObjects) != 0);
        CHECK(b.fn(game::kDeleteDeviceObjects) != 0);
        CHECK(b.fn(game::kRenderScShader) != 0);
        CHECK(b.fn(game::kAppendGlLight) != 0);
        CHECK(b.at().partBits == 0x18);
        CHECK(b.at().scAudioSiren == 0x1118);
        CHECK(b.at().scSiren == 0x1260);
        CHECK(b.at().scSurfaceTex == 0x1288);
        CHECK(b.at().scVaosCreated == 0x12c4);
        CHECK(b.at().scAmbientRgb == 0x1c6c);
        CHECK(b.at().atomEffectsLock == 0x50);
        CHECK(b.at().atomEffects == 0x58);
        CHECK(b.at().atomPosLock == 0x1c8);
        CHECK(b.at().atomPosMatrix == 0x1f0);
        CHECK(b.at().atomVector == 0x418);
        CHECK(b.at().vesselDamageLock == 0x890);
        CHECK(b.at().vesselDamage == 0x898);
        CHECK(b.at().scAirLock == 0x1010);
        CHECK(b.at().scAirPressures == 0x1028);
    }
}

TEST(a_wrong_byte_makes_one_field_unknown)
{
    if (qgetenv("CLIENT_COPIES").trimmed().isEmpty()) {
        std::printf("SKIP a_wrong_byte_makes_one_field_unknown: CLIENT_COPIES unset\n");
        return;
    }
    const QByteArray exe = readClientFile("2.0.9.1");
    QByteArray image = mapPe(exe);
    CoffSymbols syms;
    QString why;
    CHECK(syms.load(exe, &why));
    const quint32 rva = syms.rva("_ZN8DaVessel14CloakDisengageEv");
    CHECK(rva != 0);
    image[int(rva)] = char(image[int(rva)] ^ 0xff);

    Binding b;
    CHECK(b.bindImage(exe, reinterpret_cast<quintptr>(image.constData()), &why));
    CHECK(b.at().vesselCloaked == 0);
    CHECK(b.unknown().contains(QStringLiteral("DaVessel::m_Cloaked")));
    CHECK(b.at().vesselShields != 0 && b.at().vesselMoored != 0 && b.at().console != 0 && b.at().stationBlips != 0 && b.at().blipAtom != 0);
}

TEST(a_ship_not_drawn_for_two_seconds_is_gone)
{
    if (qgetenv("CLIENT_COPIES").trimmed().isEmpty()) {
        std::printf("SKIP a_ship_not_drawn_for_two_seconds_is_gone: CLIENT_COPIES unset\n");
        return;
    }
    const QByteArray exe = readClientFile("2.0.9.1");
    const QByteArray image = mapPe(exe);
    Binding b;
    QString why;
    CHECK(b.bindImage(exe, reinterpret_cast<quintptr>(image.constData()), &why));

    QByteArray fakeShip(0x2000, '\0');
    const uint32_t atom = 4242;
    std::memcpy(fakeShip.data() + b.at().atomId, &atom, sizeof atom);
    const auto* sc = reinterpret_cast<const DaSc*>(fakeShip.constData());

    ship::Ships ships(b);
    CHECK(ships.beginFrame(0.0).isEmpty());
    const OsmShip h1 = ships.handle(sc);
    CHECK(h1 != 0);
    CHECK(ships.handle(sc) == h1);
    CHECK(ships.beginFrame(1.5).isEmpty());
    const QVector<OsmShip> gone = ships.beginFrame(2.1);
    CHECK(gone == QVector<OsmShip>{h1});

    OsmShipState st = {};
    uint32_t src = 99;
    CHECK(!ships.state(h1, &st));
    CHECK(ships.systems(h1).isEmpty());
    CHECK(ships.stations(h1).isEmpty());
    CHECK(ships.contacts(h1, &src).isEmpty() && src == 0);
    CHECK(!ships.aboard(h1));

    const OsmShip h2 = ships.handle(sc);
    CHECK(h2 != 0 && h2 != h1);
}
#endif

TEST(systems_and_stations_by_part_type)
{
    CHECK(ship::systemOfType(13) == OSM_SYSTEM_FTL);
    CHECK(ship::systemOfType(19) == OSM_SYSTEM_WEAPON);
    CHECK(ship::systemOfType(20) == OSM_SYSTEM_CONSOLE);
    CHECK(ship::systemOfType(39) == OSM_SYSTEM_CONSOLE);
    CHECK(ship::systemOfType(57) == OSM_SYSTEM_TURRET);
    CHECK(ship::systemOfType(62) == OSM_SYSTEM_VEHICLE_LANDING);
    CHECK(ship::systemOfType(1) == 0);

    CHECK(ship::stationOfType(20) == OSM_STATION_COMMAND);
    CHECK(ship::stationOfType(30) == OSM_STATION_COMMAND);
    CHECK(ship::stationOfType(27) == OSM_STATION_SENSORS);
    CHECK(ship::stationOfType(37) == OSM_STATION_SENSORS);
    CHECK(ship::stationOfType(57) == OSM_STATION_TURRET);
    CHECK(ship::stationOfType(13) == 0);

    QVector<ship::SystemPart> parts;
    ship::SystemPart bay1{10, 19, {1, 2, 3}, 100};
    ship::SystemPart bay2{11, 19, {4, 5, 6}, 200};
    ship::SystemPart turret{20, 57, {7, 8, 9}, 0};
    parts << bay1 << bay2 << turret;

    const ship::SystemPart* pBay = ship::placeOf(parts, OSM_SYSTEM_WEAPON, 200);
    CHECK(pBay && pBay->part == 11);
    const ship::SystemPart* pBayFallback = ship::placeOf(parts, OSM_SYSTEM_WEAPON, 999);
    CHECK(pBayFallback && pBayFallback->part == 10);
    const ship::SystemPart* pTurret = ship::placeOf(parts, OSM_SYSTEM_TURRET, 20);
    CHECK(pTurret && pTurret->part == 20);
    CHECK(ship::placeOf(parts, OSM_SYSTEM_HULL, 0) == nullptr);
}

TEST(hull_triangles_from_packed_parts)
{
    const std::array<P3, 4> top = {{{0.0, 0.0, 2.0}, {4.0, 0.0, 2.0}, {4.0, 3.0, 2.0}, {0.0, 3.0, 2.0}}};
    const std::array<P3, 4> clear = {{{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 3.0, 0.0}, {0.0, 3.0, 0.0}}};
    const QByteArray hull = packQuads(4, 0, {{top, 1.f}, {clear, 0.f}});
    QVector<float> xyz;
    CHECK(ship::trianglesOfPacked(hull, &xyz));
    CHECK(xyz.size() == 18); // 2 triangles, 9 floats each
    for (int t = 0; t < 2; ++t) {
        const P3 a{xyz[t * 9], xyz[t * 9 + 1], xyz[t * 9 + 2]};
        const P3 b{xyz[t * 9 + 3], xyz[t * 9 + 4], xyz[t * 9 + 5]};
        const P3 c{xyz[t * 9 + 6], xyz[t * 9 + 7], xyz[t * 9 + 8]};
        const P3 n = cross(sub(b, a), sub(c, a)); // CCW outward normal points +Z
        CHECK(n.z > 0.0);
    }
    const QVector<float> before = xyz;
    CHECK(!ship::trianglesOfPacked(QByteArray("nope"), &xyz));
    CHECK(xyz == before);
}

TEST(hull_is_copied_in_pieces)
{
    const Binding empty;
    ship::Hulls hulls(empty, {});
    float buf[9] = {};
    CHECK(hulls.triangles(77, 0, buf, 1) == 0);
    CHECK(hulls.triangles(77, 0, buf, 1) == 0);
    hulls.forget(77);
    CHECK(hulls.triangles(0, 0, buf, 1) == 0);
}

TEST(contact_kinds)
{
    bool shields = false, hides = false;
    CHECK(ship::contactKind(19, &shields, &hides) == OSM_CONTACT_SHIP && !shields && !hides);
    CHECK(ship::contactKind(20, &shields, &hides) == OSM_CONTACT_SHIP && shields && !hides);
    CHECK(ship::contactKind(16, &shields, &hides) == OSM_CONTACT_SHIP && !shields && hides);
    CHECK(ship::contactKind(18, &shields, &hides) == OSM_CONTACT_STATION && shields);
    CHECK(ship::contactKind(29, &shields, &hides) == OSM_CONTACT_MISSILE);
    CHECK(ship::contactKind(3, &shields, &hides) == OSM_CONTACT_PERSON);
    CHECK(ship::contactKind(1, &shields, &hides) == OSM_CONTACT_VEHICLE);
    CHECK(ship::contactKind(2, &shields, &hides) == OSM_CONTACT_ANIMAL);
    CHECK(ship::contactKind(32, &shields, &hides) == OSM_CONTACT_BUILDING);
    CHECK(ship::contactKind(13, &shields, &hides) == OSM_CONTACT_PLANET);
    CHECK(ship::contactKind(22, &shields, &hides) == OSM_CONTACT_STAR);
    CHECK(ship::contactKind(42, &shields, &hides) == OSM_CONTACT_ASTEROID);
    CHECK(ship::contactKind(30, &shields, &hides) == OSM_CONTACT_OTHER);
}
