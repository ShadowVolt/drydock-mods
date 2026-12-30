// SPDX-License-Identifier: MIT
// Wave 2 hook core tests: #osm1-x- skip, display-pack tags, #osm1-x-sys- overrides,
// osm_image_decode caps/corruption, UTF-8 group[128] boundary, devFolders/RFC1918, manifest objects/behaviors.
#include "check.h"
#include "core/binding.h"
#include "draw/parts.h"
#include "game/calls.h"
#include "game/contacts.h"
#include "game/design.h"
#include "game/events.h"
#include "game/faces.h"
#include "game/privacy.h"
#include "game/tags.h"
#include "mods/display_packs.h"
#include "mods/host.h"
#include "mods/loader.h"
#include "mods/manifest.h"
#include "mods/servers.h"

#include <QBuffer>
#include <QColor>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstring>
#include <vector>

namespace {

QByteArray makePng(int w, int h, QColor color = QColor(10, 200, 120, 255))
{
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(color);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

void writeFileBytes(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        throw std::runtime_error("failed to write " + path.toStdString());
}

QByteArray validBaseManifest(const QString& id = QStringLiteral("myfx"))
{
    const QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), QStringLiteral("My FX")},
        {QStringLiteral("description"), QStringLiteral("Wave 2 test mod")},
        {QStringLiteral("version"), QStringLiteral("1.0.0")},
        {QStringLiteral("api"), QJsonArray{1, 1}},
        {QStringLiteral("kind"), QStringLiteral("mod")},
        {QStringLiteral("displays"), QJsonArray{}},
        {QStringLiteral("uses"), QJsonArray{QStringLiteral("parts"), QStringLiteral("effects")}},
        {QStringLiteral("native"), QStringLiteral("myfx.dll")},
        {QStringLiteral("preview"), QJsonValue::Null},
        {QStringLiteral("options"), QJsonArray{}},
        {QStringLiteral("mixins"), QJsonArray{}},
        {QStringLiteral("files"), QJsonObject{}},
    };
    return QJsonDocument(o).toJson();
}

} // namespace

// Review Focus #1: Multi-byte UTF-8 group strings at 127-byte boundary.
TEST(wave2_utf8_group_boundary_127)
{
    // "ü" is 2 UTF-8 bytes (0xC3 0xBC). 126 ASCII bytes + "ü" = 128 bytes -> must drop "ü" cleanly at 126 bytes.
    const QString nearLimit = QString(126, QLatin1Char('a')) + QStringLiteral("ü") + QStringLiteral(" #osm1-x-myfx-steam");
    char buf[128] = {};
    ship::putText(buf, nearLimit);
    const size_t n = std::strlen(buf);
    CHECK(n == 126);
    CHECK(buf[n] == '\0');
    CHECK(QString::fromUtf8(buf) == QString(126, QLatin1Char('a')));

    // Also verify Host::partsTagged sanitizes a raw buffer cut mid-UTF-8 sequence at byte 127.
    draw::Parts parts;
    OsmTaggedPart raw = {};
    raw.part = 42;
    raw.part_type = 1;
    std::memset(raw.group, 'a', 126);
    raw.group[126] = char(0xC3); // orphan lead byte of 2-byte sequence
    raw.group[127] = char(0xBC);
    parts.registerShipParts(1, {raw});

    mods::Manifest m;
    m.id = QStringLiteral("myfx");
    m.uses = mods::UseParts;
    mods::Host::Needs needs;
    needs.parts = &parts;
    mods::Host host(m, needs);
    const OsmHost& api = *host.table();

    OsmTaggedPart out = {};
    const uint32_t count = api.parts_tagged(api.self, 1, "", &out, sizeof(out), 1);
    CHECK(count == 1);
    CHECK(std::strlen(out.group) == 126);
    CHECK(out.group[126] == '\0');
}

// Review Focus #3: osm_image_decode validates PNGs, rejects corrupt/oversized/truncated inputs.
TEST(wave2_image_decode_validation)
{
    mods::Manifest m;
    m.id = QStringLiteral("imgtest");
    m.uses = 0; // available to every mod without extra `uses`
    mods::Host host(m, {});
    const OsmHost& api = *host.table();

    // Valid 2x2 PNG decode + dimension query.
    const QByteArray png2 = makePng(2, 2, QColor(12, 34, 56, 255));
    uint32_t w = 0, h = 0;
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(png2.constData()), uint32_t(png2.size()), &w, &h, nullptr, 0) == 1);
    CHECK(w == 2 && h == 2);

    uint8_t rgba[16] = {};
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(png2.constData()), uint32_t(png2.size()), &w, &h, rgba, sizeof(rgba)) == 1);
    CHECK(rgba[0] == 12 && rgba[1] == 34 && rgba[2] == 56 && rgba[3] == 255);

    // max_bytes too small.
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(png2.constData()), uint32_t(png2.size()), &w, &h, rgba, 15) == 0);

    // Empty / non-PNG / truncated PNG.
    CHECK(api.image_decode(api.self, nullptr, 0, &w, &h, rgba, sizeof(rgba)) == 0);
    const QByteArray junk = "not a png at all 1234567890";
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(junk.constData()), uint32_t(junk.size()), &w, &h, rgba, sizeof(rgba)) == 0);
    const QByteArray trunc = png2.left(png2.size() / 2);
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(trunc.constData()), uint32_t(trunc.size()), &w, &h, rgba, sizeof(rgba)) == 0);

    // Oversized 2048x2048 PNG IHDR must be rejected cleanly.
    const QByteArray big = makePng(2048, 8);
    CHECK(api.image_decode(api.self, reinterpret_cast<const uint8_t*>(big.constData()), uint32_t(big.size()), &w, &h, nullptr, 0) == 0);
}

// #osm1-x- skipped cleanly without tripping displaySeen or returning Refused::Pack.
TEST(wave2_tags_skip_osm1_x_and_resolve_display_packs)
{
    ship::Kinds kinds;
    kinds.insert(QStringLiteral("status"), false);

    CHECK(!ship::mayHaveDisplayTag(QStringLiteral("Vent #osm1-x-myfx-steam-r8")));
    CHECK(!ship::mayHaveDisplayTag(QStringLiteral("#osm1-x-sys-power")));
    const ship::AllTags onlyX = ship::parseAllTags(QStringLiteral("Vent #osm1-x-myfx-steam-r8"), kinds);
    CHECK(!onlyX.display.has_value());
    CHECK(onlyX.displayRefusal.isEmpty());

    // Stacked before a real display tag must not trip displaySeen.
    const ship::AllTags stacked = ship::parseAllTags(QStringLiteral("Bridge #osm1-x-myfx-steam-r8 #osd1-status"), kinds);
    CHECK(stacked.display.has_value());
    CHECK(stacked.display->kind == QLatin1String("status"));
    CHECK(stacked.displayRefusal.isEmpty());

    // Registered display pack resolves #osm1-<pack>-<kind> cleanly.
    mods::clearDisplayPacks();
    mods::DisplayPack pack;
    pack.id = "lcars";
    mods::DisplayDef def;
    def.kind = "hull_status";
    def.name = "Hull Status";
    def.hologram = true;
    pack.displays.push_back(def);
    mods::registerDisplayPack(std::move(pack));

    const ship::AllTags packTag = ship::parseAllTags(QStringLiteral("Console #osm1-lcars-hull_status-1h"), kinds);
    CHECK(packTag.display.has_value());
    CHECK(packTag.display->pack == QLatin1String("lcars"));
    CHECK(packTag.display->kind == QLatin1String("hull_status"));
    CHECK(packTag.display->look == 1 && packTag.display->high);
    CHECK(packTag.displayRefusal.isEmpty());

    mods::clearDisplayPacks();
}

// #osm1-x-sys-<key> overrides auto-inferred coords for all 9 canonical keys; lowest part ID wins.
TEST(wave2_system_marker_overrides)
{
    struct KeyPair { const char* key; uint32_t kind; };
    const KeyPair kAll[9] = {
        {"power", OSM_SYSTEM_POWER_PLANT},
        {"shields", OSM_SYSTEM_SHIELDS},
        {"capacitor", OSM_SYSTEM_CAPACITOR},
        {"maneuver", OSM_SYSTEM_DRIVE},
        {"sensors", OSM_SYSTEM_SENSORS},
        {"life_support", OSM_SYSTEM_LIFE_SUPPORT},
        {"fuel", OSM_SYSTEM_FUEL},
        {"hold", OSM_SYSTEM_HOLD},
        {"ftl", OSM_SYSTEM_FTL},
    };
    for (const KeyPair& kp : kAll) {
        const QString grp = QStringLiteral("Marker #osm1-x-sys-%1").arg(QLatin1String(kp.key));
        CHECK(ship::systemMarkerKey(grp) == QLatin1String(kp.key));
        CHECK(ship::systemKindForMarkerKey(QLatin1String(kp.key)) == kp.kind);
    }
    CHECK(ship::systemMarkerKey(QStringLiteral("#osm1-x-sys-bogus")).isEmpty());

    QVector<ship::SystemPart> parts;
    parts.append({10, 23, {1.f, 2.f, 3.f}, 0});                              // auto PanelPowerPlant
    parts.append({50, -int(OSM_SYSTEM_POWER_PLANT), {9.f, 8.f, 7.f}, 0});   // higher-id marker
    parts.append({30, -int(OSM_SYSTEM_POWER_PLANT), {4.f, 5.f, 6.f}, 0});   // lowest-id marker wins
    const ship::SystemPart* found = ship::placeOf(parts, OSM_SYSTEM_POWER_PLANT, 10);
    CHECK(found != nullptr);
    CHECK(found->part == 30 && found->middle[0] == 4.f && found->middle[1] == 5.f && found->middle[2] == 6.f);
}

// Dev folders & RFC1918 rules.
TEST(wave2_dev_folders_and_manifest_objects)
{
    QString why;
    const QByteArray settingsJson = R"({"off": [], "servers": ["192.168.1.50", "8.8.8.8"], "devFolders": ["C:/dev/myfx"]})";
    const mods::Settings s = mods::readSettings(settingsJson, &why);
    CHECK(s.devFolders == QStringList{QStringLiteral("C:/dev/myfx")});
    CHECK(s.servers == QStringList{QStringLiteral("192.168.1.50")});
    CHECK(mods::mayConnect(QStringLiteral("192.168.1.50"), s.servers));
    CHECK(!mods::mayConnect(QStringLiteral("8.8.8.8"), {QStringLiteral("8.8.8.8")}));
    CHECK(!mods::mayConnect(QStringLiteral("127.0.0.1"), {QStringLiteral("127.0.0.1")}));

    // Manifest reserves 'x' for displays packs.
    QJsonObject reserved = QJsonDocument::fromJson(validBaseManifest(QStringLiteral("x"))).object();
    reserved.insert(QStringLiteral("kind"), QStringLiteral("assets"));
    reserved.insert(QStringLiteral("pack_type"), QStringLiteral("displays"));
    reserved.insert(QStringLiteral("native"), QJsonValue::Null);
    CHECK(!mods::readManifest(QJsonDocument(reserved).toJson(), &why));

    // Valid Wave 2 objects[] + behaviors[] accepted.
    QJsonObject obj = QJsonDocument::fromJson(validBaseManifest(QStringLiteral("myfx"))).object();
    const QJsonObject steam{
        {QStringLiteral("id"), QStringLiteral("steam-vent")},
        {QStringLiteral("name"), QStringLiteral("Steam Vent")},
        {QStringLiteral("description"), QStringLiteral("Emits steam")},
        {QStringLiteral("category"), QStringLiteral("effects")},
        {QStringLiteral("icon"), QStringLiteral("flame")},
        {QStringLiteral("placement"), QStringLiteral("surface")},
        {QStringLiteral("gizmo"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("box")}}},
        {QStringLiteral("tag"), QJsonObject{
            {QStringLiteral("family"), QStringLiteral("custom")},
            {QStringLiteral("prefix"), QStringLiteral("#osm1-x-myfx-steam")},
            {QStringLiteral("format"), QStringLiteral("#osm1-x-myfx-steam-{rate}")},
        }},
        {QStringLiteral("params"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("note")}, {QStringLiteral("name"), QStringLiteral("Note")}, {QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("default"), QStringLiteral("ok")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("pack")}, {QStringLiteral("name"), QStringLiteral("Pack")}, {QStringLiteral("type"), QStringLiteral("pack-ref")}, {QStringLiteral("pack_type"), QStringLiteral("displays")}},
        }},
    };
    obj.insert(QStringLiteral("objects"), QJsonArray{steam});
    CHECK(mods::readManifest(QJsonDocument(obj).toJson(), &why).has_value());

    // Wrong custom prefix (missing -x-<mod.id>-) rejected.
    QJsonObject badSteam = steam;
    badSteam.insert(QStringLiteral("tag"), QJsonObject{
        {QStringLiteral("family"), QStringLiteral("custom")},
        {QStringLiteral("prefix"), QStringLiteral("#osm1-other-steam")},
        {QStringLiteral("format"), QStringLiteral("#osm1-other-steam-{rate}")},
    });
    obj.insert(QStringLiteral("objects"), QJsonArray{badSteam});
    CHECK(!mods::readManifest(QJsonDocument(obj).toJson(), &why).has_value());

    // Dev folder scanned via DRYDOCK_DEV_MODS_DIRS is strictly unsigned / local-only.
    QTemporaryDir tmp;
    const QString devModDir = tmp.filePath(QStringLiteral("myfx-dev"));
    QDir().mkpath(devModDir);
    writeFileBytes(devModDir + QStringLiteral("/mod.json"), validBaseManifest(QStringLiteral("myfx")));
    QStringList logs;
    const Binding noGame;
    const QByteArray prevEnv = qgetenv("DRYDOCK_DEV_MODS_DIRS");
    qputenv("DRYDOCK_DEV_MODS_DIRS", devModDir.toLocal8Bit());
    {
        QDir emptyMods(tmp.filePath(QStringLiteral("mods")));
        QDir().mkpath(emptyMods.path());
        mods::Loader loader(noGame, tmp.path(), [&](const QString& line) { logs << line; });
        loader.start(emptyMods);
        // With no game hooks to enforce server blocking, unsigned dev mod MUST NOT run.
        CHECK(loader.running().isEmpty());
        bool sawBlockMsg = false;
        for (const QString& l : qAsConst(logs))
            if (l.contains(QStringLiteral("aren't signed")) || l.contains(QStringLiteral("only connects")) || l.contains(QStringLiteral("no mods run")))
                sawBlockMsg = true;
        CHECK(sawBlockMsg);
    }
    if (prevEnv.isEmpty())
        qunsetenv("DRYDOCK_DEV_MODS_DIRS");
    else
        qputenv("DRYDOCK_DEV_MODS_DIRS", prevEnv);
}

TEST(v12_cases_tags_with_dd_navmap)
{
    const QJsonObject root = check::cases("tags");
    ship::Kinds kinds;
    const QJsonObject kindsObj = root.value(QStringLiteral("kinds")).toObject();
    for (auto it = kindsObj.begin(); it != kindsObj.end(); ++it)
        kinds.insert(it.key(), it.value().toString() == QLatin1String("hologram"));
    CHECK(kinds.size() == 7);
    // Per contract: line 22 (#osm1-dd-navmap-4h-z80-f25-holo-up) expects acceptance even though
    // "dd:navmap" is not in cases/tags.json's base "kinds" map; register locally right after verifying base map.
    kinds.insert(QStringLiteral("dd:navmap"), true);

    const QJsonArray list = root.value(QStringLiteral("cases")).toArray();
    CHECK(!list.isEmpty());
    for (const QJsonValue& v : list) {
        const QJsonObject c = v.toObject();
        const QString group = c.value(QStringLiteral("group")).toString();
        const ship::AllTags all = ship::parseAllTags(group, kinds);
        if (c.contains(QStringLiteral("refused"))) {
            CHECK(!all.display.has_value());
            CHECK(all.displayRefusal == c.value(QStringLiteral("refused")).toString());
        } else if (c.value(QStringLiteral("tag")).isNull()) {
            CHECK(!all.display.has_value());
        } else {
            const QJsonObject want = c.value(QStringLiteral("tag")).toObject();
            CHECK(all.display.has_value());
            if (all.display) {
                CHECK(all.display->version == want.value(QStringLiteral("version")).toInt(1));
                CHECK(all.display->kind == want.value(QStringLiteral("kind")).toString());
                CHECK(all.display->look == want.value(QStringLiteral("look")).toInt());
                CHECK(all.display->high == want.value(QStringLiteral("high")).toBool());
                CHECK(all.display->scale100 == want.value(QStringLiteral("scale_100")).toInt());
                CHECK(all.display->up == want.value(QStringLiteral("up")).toBool());
                if (want.contains(QStringLiteral("raise_10")))
                    CHECK(all.display->raise10 == want.value(QStringLiteral("raise_10")).toInt());
                if (want.contains(QStringLiteral("holo")))
                    CHECK(all.display->holo == want.value(QStringLiteral("holo")).toBool());
                if (want.value(QStringLiteral("pack")).isString())
                    CHECK(all.display->pack == want.value(QStringLiteral("pack")).toString());
            }
        }
    }
}

TEST(v12_a7_a8_contacts_and_missiles)
{
    // A8: cloaked ships retained ONLY on source == 1.
    OsmContact normal = {};
    normal.id = 1;
    normal.kind = OSM_CONTACT_SHIP;
    OsmContact cloaked = {};
    cloaked.id = 2;
    cloaked.kind = OSM_CONTACT_SHIP;
    cloaked.flags = OSM_HIDES;
    QVector<OsmContact> s1{normal, cloaked};
    ship::filterHiddenContacts(&s1, 1);
    CHECK(s1.size() == 2);
    QVector<OsmContact> s2{normal, cloaked};
    ship::filterHiddenContacts(&s2, 2);
    CHECK(s2.size() == 1 && s2[0].id == 1);

    // A7: missile velocity approach classification.
    const float at[3] = {0.f, 1000.f, 0.f};
    const float incoming[3] = {0.f, -200.f, 0.f};
    const float passing[3] = {500.f, -200.f, 0.f};
    CHECK(ship::missileComesAtShip(at, incoming));
    CHECK(!ship::missileComesAtShip(at, passing));
    OsmContact m = {};
    m.kind = OSM_CONTACT_MISSILE;
    m.stance = OSM_ENEMY;
    std::memcpy(m.at, at, sizeof(at));
    std::memcpy(m.velocity_fps, incoming, sizeof(incoming));
    ship::classifyMissileContact(&m);
    CHECK((m.flags & OSM_COMES_AT_US) != 0);
}

TEST(v12_d1_privacy_scrubber)
{
    CHECK(ship::scrubUnnamedSystem(QStringLiteral("A12'B3'C45'd")).isEmpty());
    CHECK(ship::scrubUnnamedSystem(QStringLiteral("Sector A12'B3'C45'd orbit")).contains(QStringLiteral("UNNAMED")));
    CHECK(ship::scrubUnnamedSystem(QStringLiteral("Sol")).contains(QStringLiteral("Sol")));
    const QString coords = ship::scrubUnnamedSystem(QStringLiteral("Target (12.3, -45.6, 78.9)"));
    CHECK(coords.contains(QStringLiteral("(-, -, -)")));
}

TEST(v12_d2_events_19_to_26)
{
    ship::ShipCopy before;
    before.aboard = true;
    before.state.size = sizeof(OsmShipState);
    before.state.has = OSM_HAS_ON | OSM_HAS_FIRE;
    before.state.on = OSM_LIFE_SUPPORT | OSM_POWER_PLANT | OSM_SHIELDS;
    before.state.burning = 0;
    OsmStation playerSeat = {};
    playerSeat.who = OSM_THIS_PLAYER;
    before.stations.append(playerSeat);

    ship::ShipCopy after = before;
    after.state.on = 0; // lost air, power, shields
    after.state.burning = 1; // fire started
    OsmWeapon bay = {1, OSM_WEAPON_BAY, 1, OSM_WEAPON_FIRING, {}};
    OsmWeapon tur = {2, OSM_WEAPON_TURRET, 1, OSM_WEAPON_FIRING, {}};
    after.weapons.append(bay);
    after.weapons.append(tur);
    ship::ShotEntry se;
    se.shot = {10, OSM_SHOT_AT_SHIP, {0, 0, 0}, {0, 0, 0}, 0.1f};
    after.shots.append(se);

    const QVector<OsmEvent> ev = ship::eventsBetween(before, after);
    const auto hasKind = [&](uint32_t kind) {
        for (const OsmEvent& e : ev)
            if (e.kind == kind)
                return true;
        return false;
    };
    CHECK(hasKind(OSM_EVENT_WEAPONS_FIRED));
    CHECK(hasKind(OSM_EVENT_TURRETS_FIRED));
    CHECK(hasKind(OSM_EVENT_UNDER_FIRE));
    CHECK(hasKind(OSM_EVENT_AIR_LOST));
    CHECK(hasKind(OSM_EVENT_POWER_LOST));
    CHECK(hasKind(OSM_EVENT_FIRE));
    CHECK(hasKind(OSM_EVENT_SHIELDS_OFF));

    // Shields coming back up emits OSM_EVENT_SHIELDS_UP.
    ship::ShipCopy afterUp = after;
    afterUp.state.on |= OSM_SHIELDS;
    const QVector<OsmEvent> evUp = ship::eventsBetween(after, afterUp);
    bool sawShieldsUp = false;
    for (const OsmEvent& e : evUp)
        if (e.kind == OSM_EVENT_SHIELDS_UP)
            sawShieldsUp = true;
    CHECK(sawShieldsUp);
}

TEST(v12_d5_faces_in_building_hull_quad)
{
    // Pack a part type 4 (Hull) quad tagged #osd2-status-f25-holo.
    QByteArray ba;
    QDataStream out(&ba, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_4_1);
    out << quint8(4) << quint8(0xf0) << quint8(0x11) << quint32(0) << QString() << QStringLiteral("Lobby #osd2-status-f25-holo");
    out << quint32(1);
    out << quint8(2) << quint8(0x00); // quad, default attributes
    const double pts[4][3] = {{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 0.0, 3.0}, {0.0, 0.0, 3.0}};
    const float uvs[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const int order[6] = {0, 3, 2, 2, 1, 0};
    for (int idx : order)
        out << pts[idx][0] << pts[idx][1] << pts[idx][2] << uvs[idx][0] << uvs[idx][1] << 0.0 << -1.0 << 0.0 << quint8(0);

    ship::Kinds kinds;
    kinds.insert(QStringLiteral("status"), false);
    QVector<ship::Face> faces;
    CHECK(ship::facesInBuilding({ba}, kinds, &faces));
    CHECK(faces.size() == 1);
    if (faces.size() == 1) {
        CHECK(faces[0].tag.kind == QLatin1String("status"));
        CHECK(faces[0].tag.raise10 == 25);
        CHECK(faces[0].tag.holo);
    }
}

namespace {
QByteArray makeBuildingHullPart(const QString& group)
{
    QByteArray ba;
    QDataStream out(&ba, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_4_1);
    out << quint8(4) << quint8(0xf0) << quint8(0x11) << quint32(0) << QString() << group;
    out << quint32(1);
    out << quint8(2) << quint8(0x00);
    const double pts[4][3] = {{0.0, 0.0, 0.0}, {4.0, 0.0, 0.0}, {4.0, 0.0, 3.0}, {0.0, 0.0, 3.0}};
    const float uvs[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const int order[6] = {0, 3, 2, 2, 1, 0};
    for (int idx : order)
        out << pts[idx][0] << pts[idx][1] << pts[idx][2] << uvs[idx][0] << uvs[idx][1] << 0.0 << -1.0 << 0.0 << quint8(0);
    return ba;
}

int g_bdOpenCount = 0;
uint32_t g_bdLastHologram = 0;
uint32_t g_bdLastHolo = 0;
int g_bdDrawCount = 0;
int g_bdCloseCount = 0;
int bdStart() { return 1; }
void bdStop() {}
void bdOpen(OsmDisplay, const OsmDisplayInfo* info)
{
    ++g_bdOpenCount;
    if (info) {
        g_bdLastHologram = info->hologram;
        g_bdLastHolo = info->holo;
    }
}
void bdClose(OsmDisplay) { ++g_bdCloseCount; }
void bdDraw(OsmDisplay, double) { ++g_bdDrawCount; }
void bdEvent(OsmShip, const OsmEvent*) {}
} // namespace

TEST(v12_tags_pack_id_bounds_and_case_consistency)
{
    ship::Kinds kinds;
    kinds.insert(QStringLiteral("dd:status"), false);

    // 1-char, digit-leading, and >40-char #osm1- pack IDs refused.
    const ship::AllTags oneChar = ship::parseAllTags(QStringLiteral("#osm1-a-status"), kinds);
    CHECK(!oneChar.display.has_value() && oneChar.displayRefusal == QLatin1String("form"));
    const ship::AllTags digitLead = ship::parseAllTags(QStringLiteral("#osm1-1dd-status"), kinds);
    CHECK(!digitLead.display.has_value() && digitLead.displayRefusal == QLatin1String("form"));
    const ship::AllTags tooLong = ship::parseAllTags(QStringLiteral("#osm1-%1-status").arg(QString(41, QLatin1Char('a'))), kinds);
    CHECK(!tooLong.display.has_value() && tooLong.displayRefusal == QLatin1String("form"));
    const ship::AllTags valid40 = ship::parseAllTags(QStringLiteral("#osm1-%1-status").arg(QString(40, QLatin1Char('a'))), kinds);
    CHECK(!valid40.display.has_value() && valid40.displayRefusal == QLatin1String("pack"));

    // Case consistency between mayHaveDisplayTag and parseAllTags for #OSM1-anim-spin.
    CHECK(ship::mayHaveDisplayTag(QStringLiteral("#OSM1-anim-spin")));
    const ship::AllTags upperAnim = ship::parseAllTags(QStringLiteral("#OSM1-anim-spin"), kinds);
    CHECK(!upperAnim.display.has_value() && upperAnim.displayRefusal == QLatin1String("form"));
    CHECK(!ship::mayHaveDisplayTag(QStringLiteral("#osm1-anim-spin")));
}

TEST(v12_building_drawn_qualified_pack_holo_and_forget)
{
    g_bdOpenCount = 0;
    g_bdLastHologram = 0;
    g_bdLastHolo = 0;
    g_bdDrawCount = 0;
    g_bdCloseCount = 0;

    mods::clearDisplayPacks();
    mods::DisplayPack dp;
    dp.id = "bdpack";
    mods::DisplayDef def;
    def.kind = "sign";
    def.name = "Sign";
    def.hologram = false;
    dp.displays.push_back(def);
    mods::registerDisplayPack(std::move(dp));

    QTemporaryDir tmp;
    const Binding noGame;
    mods::Loader loader(noGame, tmp.path(), [](const QString&) {});

    mods::Manifest m;
    m.id = QStringLiteral("bd-code-mod");
    m.tagId = QStringLiteral("bdmod");
    m.displays.append({QStringLiteral("board"), false});
    m.uses = mods::UsePanels;
    OsmMod calls = {};
    calls.size = sizeof(calls);
    calls.start = bdStart;
    calls.stop = bdStop;
    calls.display_open = bdOpen;
    calls.display_close = bdClose;
    calls.display_draw = bdDraw;
    calls.event = bdEvent;
    loader.registerModForTest(m, calls);

    const double identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float origin[3] = {10.f, 20.f, 30.f};
    const int fakeBd = 1;
    const QVector<QByteArray> parts{
        makeBuildingHullPart(QStringLiteral("Sign #osm1-bdpack-sign-holo")),
        makeBuildingHullPart(QStringLiteral("Board #osm1-bdmod-board-holo")),
    };

    const OsmBuilding firstHandle = loader.buildings()->handleFor(&fakeBd);
    CHECK(firstHandle != 0);
    // Call buildingDrawn; note m_painter.drawAll would need a GL context if non-empty,
    // so verify open/draw/holo and no crash with packDef + qualified code mod (code mod doesn't emit panel steps).
    loader.buildingDrawn(&fakeBd, origin, identity, parts, 1.0, 42);
    CHECK(g_bdOpenCount == 1);
    CHECK(g_bdDrawCount == 1);
    CHECK(g_bdLastHologram == 1u);
    CHECK(g_bdLastHolo == 1u);

    loader.stop();
    CHECK(g_bdCloseCount == 1);
    // After stop() -> closeAllBuilding -> m_buildings.forget(), re-acquiring handle yields a new handle id.
    const OsmBuilding nextHandle = loader.buildings()->handleFor(&fakeBd);
    CHECK(nextHandle != 0 && nextHandle != firstHandle);

    mods::clearDisplayPacks();
}

TEST(parts_live_transform_tracking_and_cleanup)
{
    draw::Parts parts;
    const OsmShip shipA = 101;
    const OsmShip shipB = 202;

    OsmTaggedPart p1 = {};
    p1.part = 7;
    p1.part_type = draw::Parts::kPartTypeMesh;
    OsmTaggedPart p2 = {};
    p2.part = 8;
    p2.part_type = draw::Parts::kPartTypeHull;
    parts.registerShipParts(shipA, {p1, p2});
    parts.registerShipParts(shipB, {p1});

    float out[16] = {};
    CHECK(!parts.partTransform(shipA, 7, out));
    CHECK(!parts.partTransform(shipA, 999, out));
    CHECK(!parts.partTransform(0, 7, out));

    const OsmMesh m1 = parts.meshOf(QStringLiteral("modA"), shipA, 7);
    const OsmMesh m2 = parts.meshOf(QStringLiteral("modB"), shipA, 8);
    const OsmMesh m3 = parts.meshOf(QStringLiteral("modA"), shipB, 7);
    CHECK(m1 != 0 && m2 != 0 && m3 != 0);

    const float mat1[16] = {
        1.f, 0.f, 0.f, 0.f,
        0.f, 0.f, 1.f, 0.f,
        0.f, -1.f, 0.f, 0.f,
        2.f, 3.f, 4.f, 1.f,
    };
    const float mat2[16] = {
        1.f, 0.f, 0.f, 0.f,
        0.f, 1.f, 0.f, 0.f,
        0.f, 0.f, 1.f, 0.f,
        5.f, 6.f, 7.f, 1.f,
    };

    parts.drawMesh(QStringLiteral("modA"), shipA, m1, mat1, 0xffffffffu, 0.f);
    parts.drawMesh(QStringLiteral("modB"), shipA, m2, mat2, 0xffffffffu, 0.f);
    parts.drawMesh(QStringLiteral("modA"), shipB, m3, mat1, 0xffffffffu, 0.f);

    CHECK(parts.partTransform(shipA, 7, out));
    for (int i = 0; i < 16; ++i)
        CHECK(out[i] == mat1[i]);
    CHECK(parts.partTransform(shipA, 8, out));
    for (int i = 0; i < 16; ++i)
        CHECK(out[i] == mat2[i]);
    CHECK(parts.partTransform(shipB, 7, out));
    CHECK(!parts.partTransform(shipA, 99, out));

    // stopMod clears only modA's transforms across ships, leaving modB intact.
    parts.stopMod(QStringLiteral("modA"));
    CHECK(!parts.partTransform(shipA, 7, out));
    CHECK(!parts.partTransform(shipB, 7, out));
    CHECK(parts.partTransform(shipA, 8, out));
    for (int i = 0; i < 16; ++i)
        CHECK(out[i] == mat2[i]);

    // forgetShip clears remaining transforms on shipA.
    parts.forgetShip(shipA);
    CHECK(!parts.partTransform(shipA, 8, out));
}
