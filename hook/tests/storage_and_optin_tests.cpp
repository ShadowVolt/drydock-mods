// SPDX-License-Identifier: MIT
// default_enabled opt-in truth table, "npc" pack type, self-folder asset extensions
// (.png/.osmm/.osma on both signed and unsigned paths), sandboxed async persistent Storage, and Loader
// API 1.3 gating / dispatchUiEvent / buildingDraw / worldTick / stopMod flush cleanup.
#include "check.h"
#include "core/binding.h"
#include "mods/host.h"
#include "mods/loader.h"
#include "mods/manifest.h"
#include "mods/packs.h"
#include "mods/storage.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QReadWriteLock>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace mods;

namespace {

void writeBytes(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        throw std::runtime_error("failed to write " + path.toStdString());
}

QByteArray sha256Hex(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QByteArray baseModManifest(const QString& id = QStringLiteral("optin-mod"))
{
    const QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), QStringLiteral("Opt-In Test")},
        {QStringLiteral("description"), QStringLiteral("API 1.3 opt-in test manifest")},
        {QStringLiteral("version"), QStringLiteral("1.0.0")},
        {QStringLiteral("api"), QJsonArray{1, 3}},
        {QStringLiteral("kind"), QStringLiteral("mod")},
        {QStringLiteral("displays"), QJsonArray{}},
        {QStringLiteral("uses"), QJsonArray{QStringLiteral("actors"), QStringLiteral("ui"), QStringLiteral("storage")}},
        {QStringLiteral("native"), QStringLiteral("optin.dll")},
        {QStringLiteral("preview"), QJsonValue::Null},
        {QStringLiteral("options"), QJsonArray{}},
        {QStringLiteral("mixins"), QJsonArray{}},
        {QStringLiteral("files"), QJsonObject{}},
    };
    return QJsonDocument(o).toJson();
}

QByteArray npcPackManifest(const QString& id = QStringLiteral("community-npcs"))
{
    const QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), QStringLiteral("Community NPCs")},
        {QStringLiteral("description"), QStringLiteral("API 1.3 npc expansion pack")},
        {QStringLiteral("version"), QStringLiteral("1.0.0")},
        {QStringLiteral("api"), QJsonArray{1, 3}},
        {QStringLiteral("kind"), QStringLiteral("assets")},
        {QStringLiteral("pack_type"), QStringLiteral("npc")},
        {QStringLiteral("displays"), QJsonArray{}},
        {QStringLiteral("uses"), QJsonArray{}},
        {QStringLiteral("native"), QJsonValue::Null},
        {QStringLiteral("preview"), QJsonValue::Null},
        {QStringLiteral("options"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("npc-pack")},
                {QStringLiteral("name"), QStringLiteral("NPC Pack")},
                {QStringLiteral("type"), QStringLiteral("pack-ref")},
                {QStringLiteral("pack_type"), QStringLiteral("npc")},
            }
        }},
        {QStringLiteral("mixins"), QJsonArray{}},
        {QStringLiteral("files"), QJsonObject{}},
    };
    return QJsonDocument(o).toJson();
}

const Binding& noGameBinding()
{
    static const Binding b;
    return b;
}

bool hasTempFiles(const QDir& dir)
{
    const QStringList entries = dir.entryList(QDir::Files | QDir::Hidden);
    for (const QString& name : entries) {
        if (name.contains(QLatin1String(".tmp")) || name.endsWith(QLatin1String(".part")))
            return true;
    }
    return false;
}

// Synthetic mod callback tracking for Loader gating tests.
int g_t3ActorsShipDraw = 0;
int g_t3ActorsWorldTick = 0;
int g_t3ActorsBuildingDraw = 0;
OsmBuilding g_t3LastBuilding = 0;
int g_t3ActorsStopCount = 0;
bool g_t3CrashOnShipDraw = false;
QVector<OsmEvent> g_t3UiEvents;
int g_t3EventsOnlyCount = 0;

int t3NoopStart() { return 1; }
void t3NoopStop() {}
void t3ActorsStop() { ++g_t3ActorsStopCount; }
void t3NoopOpen(OsmDisplay, const OsmDisplayInfo*) {}
void t3NoopClose(OsmDisplay) {}
void t3NoopDraw(OsmDisplay, double) {}
void t3NoopEvent(OsmShip, const OsmEvent*) {}
void t3ActorsShipDraw(OsmShip, double)
{
    ++g_t3ActorsShipDraw;
    if (g_t3CrashOnShipDraw)
        throw std::runtime_error("synthetic crash");
}
void t3ActorsWorldTick(double) { ++g_t3ActorsWorldTick; }
void t3ActorsBuildingDraw(OsmBuilding b, double)
{
    ++g_t3ActorsBuildingDraw;
    g_t3LastBuilding = b;
}
void t3UiEvent(OsmShip, const OsmEvent* e)
{
    if (e)
        g_t3UiEvents.append(*e);
}
void t3EventsOnly(OsmShip, const OsmEvent*) { ++g_t3EventsOnlyCount; }

} // namespace

TEST(t3_optin_manifest_and_settings_truth_table)
{
    QString why;

    // Default when omitted is true.
    const std::optional<Manifest> omitted = readManifest(baseModManifest(), &why);
    CHECK(omitted.has_value());
    CHECK(omitted && omitted->defaultEnabled);

    // Explicit false and true.
    QJsonObject objFalse = QJsonDocument::fromJson(baseModManifest()).object();
    objFalse.insert(QStringLiteral("default_enabled"), false);
    const std::optional<Manifest> mFalse = readManifest(QJsonDocument(objFalse).toJson(), &why);
    CHECK(mFalse.has_value());
    CHECK(mFalse && !mFalse->defaultEnabled);

    QJsonObject objTrue = QJsonDocument::fromJson(baseModManifest()).object();
    objTrue.insert(QStringLiteral("default_enabled"), true);
    const std::optional<Manifest> mTrue = readManifest(QJsonDocument(objTrue).toJson(), &why);
    CHECK(mTrue.has_value());
    CHECK(mTrue && mTrue->defaultEnabled);

    // Non-boolean default_enabled rejected.
    QJsonObject objBad = QJsonDocument::fromJson(baseModManifest()).object();
    objBad.insert(QStringLiteral("default_enabled"), QStringLiteral("false"));
    CHECK(!readManifest(QJsonDocument(objBad).toJson(), &why) && why.startsWith(QStringLiteral("default_enabled")));

    // "npc" pack_type accepted (including hyphenated id and pack-ref option).
    const std::optional<Manifest> npc = readManifest(npcPackManifest(), &why);
    CHECK(npc.has_value());
    CHECK(npc && npc->packType == QLatin1String("npc"));

    // Opt-in truth table via Settings + isModEnabled().
    const Settings empty = readSettings(QByteArrayLiteral("{}"), &why);
    CHECK(why.isEmpty());
    CHECK(empty.on.isEmpty() && empty.off.isEmpty());

    const Settings onOnly = readSettings(QByteArrayLiteral(R"({"on": ["optin-mod"]})"), &why);
    CHECK(why.isEmpty());
    CHECK(onOnly.on == QStringList{QStringLiteral("optin-mod")});

    const Settings onAndOff = readSettings(QByteArrayLiteral(R"({"on": ["optin-mod"], "off": ["optin-mod"]})"), &why);
    CHECK(why.isEmpty());

    const Settings offOnly = readSettings(QByteArrayLiteral(R"({"off": ["optin-mod"]})"), &why);
    CHECK(why.isEmpty());

    const Settings badOn = readSettings(QByteArrayLiteral(R"({"on": [123]})"), &why);
    CHECK(badOn.on.isEmpty() && why.contains(QStringLiteral("on")));

    if (mFalse && mTrue) {
        CHECK(!isModEnabled(*mFalse, empty));
        CHECK(isModEnabled(*mFalse, onOnly));
        CHECK(!isModEnabled(*mFalse, onAndOff));
        CHECK(!isModEnabled(*mFalse, offOnly));

        CHECK(isModEnabled(*mTrue, empty));
        CHECK(isModEnabled(*mTrue, onOnly));
        CHECK(!isModEnabled(*mTrue, onAndOff));
        CHECK(!isModEnabled(*mTrue, offOnly));
    }

    // writeSettings 2-arg preserves "on"; 3-arg writes both "off" and "on".
    const QByteArray kept = writeSettings(QByteArrayLiteral(R"({"on":["optin-mod"],"off":[],"extra":7})"), {QStringLiteral("other")});
    const QJsonObject keptObj = QJsonDocument::fromJson(kept).object();
    CHECK(keptObj.value(QStringLiteral("on")).toArray() == QJsonArray{QStringLiteral("optin-mod")});
    CHECK(keptObj.value(QStringLiteral("off")).toArray() == QJsonArray{QStringLiteral("other")});
    CHECK(keptObj.value(QStringLiteral("extra")).toInt() == 7);

    const QByteArray updated = writeSettings(kept, {QStringLiteral("b")}, {QStringLiteral("a"), QStringLiteral("c")});
    const QJsonObject updObj = QJsonDocument::fromJson(updated).object();
    CHECK(updObj.value(QStringLiteral("off")).toArray() == QJsonArray{QStringLiteral("b")});
    CHECK(updObj.value(QStringLiteral("on")).toArray() == QJsonArray({QStringLiteral("a"), QStringLiteral("c")}));
    CHECK(updObj.value(QStringLiteral("extra")).toInt() == 7);

    // runtime_hidden boolean accepted on objects[] and non-bool rejected.
    QJsonObject withRh = QJsonDocument::fromJson(baseModManifest(QStringLiteral("myfx"))).object();
    const QJsonObject rhObj{
        {QStringLiteral("id"), QStringLiteral("npc-seat")},
        {QStringLiteral("name"), QStringLiteral("NPC Seat")},
        {QStringLiteral("description"), QStringLiteral("Seat marker")},
        {QStringLiteral("category"), QStringLiteral("utility")},
        {QStringLiteral("icon"), QStringLiteral("marker")},
        {QStringLiteral("placement"), QStringLiteral("floor")},
        {QStringLiteral("runtime_hidden"), true},
        {QStringLiteral("gizmo"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("pin")}}},
        {QStringLiteral("tag"), QJsonObject{
            {QStringLiteral("family"), QStringLiteral("custom")},
            {QStringLiteral("prefix"), QStringLiteral("#osm1-x-myfx-seat")},
            {QStringLiteral("format"), QStringLiteral("#osm1-x-myfx-seat")},
        }},
    };
    withRh.insert(QStringLiteral("objects"), QJsonArray{rhObj});
    CHECK(readManifest(QJsonDocument(withRh).toJson(), &why).has_value());

    QJsonObject badRhObj = rhObj;
    badRhObj.insert(QStringLiteral("runtime_hidden"), QStringLiteral("yes"));
    withRh.insert(QStringLiteral("objects"), QJsonArray{badRhObj});
    CHECK(!readManifest(QJsonDocument(withRh).toJson(), &why) && why.contains(QStringLiteral("runtime_hidden")));
}

TEST(t3_packs_self_folder_extensions_and_npc_type)
{
    QTemporaryDir tmp;
    const QDir dir(tmp.path());
    QDir().mkpath(dir.filePath(QStringLiteral("sub")));

    const QByteArray wav = "RIFF\x24\x00\x00\x00WAVEfmt ";
    const QByteArray ogg = "OggS\x00\x02";
    const QByteArray js = R"({"ok":true})";
    const QByteArray png = "\x89PNG\r\n\x1a\nfake";
    const QByteArray osmm = "OSMM\x02\x00\x00\x00";
    const QByteArray osma = "OSMA\x01\x00\x00\x00";
    const QByteArray bad = "nope";

    writeBytes(dir.filePath(QStringLiteral("a.wav")), wav);
    writeBytes(dir.filePath(QStringLiteral("b.ogg")), ogg);
    writeBytes(dir.filePath(QStringLiteral("c.json")), js);
    writeBytes(dir.filePath(QStringLiteral("d.png")), png);
    writeBytes(dir.filePath(QStringLiteral("e.osmm")), osmm);
    writeBytes(dir.filePath(QStringLiteral("f.osma")), osma);
    writeBytes(dir.filePath(QStringLiteral("g.txt")), bad);
    writeBytes(dir.filePath(QStringLiteral("h.dll")), bad);
    writeBytes(dir.filePath(QStringLiteral("mod.json")), js);
    writeBytes(dir.filePath(QStringLiteral("sub/nested.png")), png);

    // Signed path: all 6 extensions exposed and SHA-256 verified; disallowed/nested rejected.
    QHash<QString, QByteArray> signedFiles;
    signedFiles.insert(QStringLiteral("a.wav"), sha256Hex(wav));
    signedFiles.insert(QStringLiteral("b.ogg"), sha256Hex(ogg));
    signedFiles.insert(QStringLiteral("c.json"), sha256Hex(js));
    signedFiles.insert(QStringLiteral("d.png"), sha256Hex(png));
    signedFiles.insert(QStringLiteral("e.osmm"), sha256Hex(osmm));
    signedFiles.insert(QStringLiteral("f.osma"), sha256Hex(osma));
    signedFiles.insert(QStringLiteral("g.txt"), sha256Hex(bad));
    signedFiles.insert(QStringLiteral("mod.json"), sha256Hex(js));
    signedFiles.insert(QStringLiteral("sub/nested.png"), sha256Hex(png));
    signedFiles.insert(QStringLiteral("../escape.png"), sha256Hex(png));

    Packs packs;
    CHECK(packs.registerModFolder(QStringLiteral("signed-npc"), dir, true, signedFiles));
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("a.wav"), Packs::kMaxFileBytes) == wav);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("b.ogg"), Packs::kMaxFileBytes) == ogg);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("c.json"), Packs::kMaxFileBytes) == js);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("d.png"), Packs::kMaxFileBytes) == png);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("e.osmm"), Packs::kMaxFileBytes) == osmm);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("f.osma"), Packs::kMaxFileBytes) == osma);
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("g.txt"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("mod.json"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("sub/nested.png"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("../escape.png"), Packs::kMaxFileBytes).isEmpty());

    // Tampered SHA-256 on signed .png must be rejected on read.
    writeBytes(dir.filePath(QStringLiteral("d.png")), QByteArray("\x89PNG\r\n\x1a\ntamp"));
    CHECK(packs.readFileForMod(QStringLiteral("signed-npc"), QString(), QStringLiteral("d.png"), Packs::kMaxFileBytes).isEmpty());
    writeBytes(dir.filePath(QStringLiteral("d.png")), png);

    // Unsigned dev-build path: discovers all 6 extensions even when omitted from `files`.
    CHECK(packs.registerModFolder(QStringLiteral("dev-npc"), dir, false, {}));
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("a.wav"), Packs::kMaxFileBytes) == wav);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("b.ogg"), Packs::kMaxFileBytes) == ogg);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("c.json"), Packs::kMaxFileBytes) == js);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("d.png"), Packs::kMaxFileBytes) == png);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("e.osmm"), Packs::kMaxFileBytes) == osmm);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("f.osma"), Packs::kMaxFileBytes) == osma);
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("g.txt"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("h.dll"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("mod.json"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("dev-npc"), QString(), QStringLiteral("sub/nested.png"), Packs::kMaxFileBytes).isEmpty());

    // Community "npc" pack registration rejects nested/unsafe files and exposes valid ones.
    QHash<QString, QByteArray> packFiles;
    packFiles.insert(QStringLiteral("d.png"), sha256Hex(png));
    packFiles.insert(QStringLiteral("e.osmm"), sha256Hex(osmm));
    packFiles.insert(QStringLiteral("f.osma"), sha256Hex(osma));
    CHECK(packs.registerPack(QStringLiteral("community-npcs"), QStringLiteral("npc"), dir, true, packFiles));
    CHECK(packs.list(QStringLiteral("npc")) == QStringList{QStringLiteral("community-npcs")});

    QHash<QString, QByteArray> badPackFiles = packFiles;
    badPackFiles.insert(QStringLiteral("sub/nested.png"), sha256Hex(png));
    CHECK(!packs.registerPack(QStringLiteral("bad-npcs"), QStringLiteral("npc"), dir, true, badPackFiles));

    // Deterministic 512-file cap on signed registerModFolder: sorted keys keep a_000..a_511 and drop a_512.
    QTemporaryDir capTmp;
    const QDir capDir(capTmp.path());
    QHash<QString, QByteArray> capFiles;
    for (int i = 0; i < 513; ++i) {
        const QString name = QStringLiteral("a_%1.png").arg(i, 3, 10, QLatin1Char('0'));
        writeBytes(capDir.filePath(name), png);
        capFiles.insert(name, sha256Hex(png));
    }
    CHECK(packs.registerModFolder(QStringLiteral("cap-npc"), capDir, true, capFiles));
    CHECK(packs.readFileForMod(QStringLiteral("cap-npc"), QString(), QStringLiteral("a_000.png"), Packs::kMaxFileBytes) == png);
    CHECK(packs.readFileForMod(QStringLiteral("cap-npc"), QString(), QStringLiteral("a_511.png"), Packs::kMaxFileBytes) == png);
    CHECK(packs.readFileForMod(QStringLiteral("cap-npc"), QString(), QStringLiteral("a_512.png"), Packs::kMaxFileBytes).isEmpty());
}

TEST(t3_storage_roundtrip_isolation_and_atomic_flush)
{
    QTemporaryDir tmp;
    const QDir root(QDir(tmp.path()).filePath(QStringLiteral("storage")));

    {
        Storage st(root);
        const QByteArray v1 = "captain-met";
        const QByteArray v2 = "order:clear-room";
        const QByteArray vUpper = "UPPER";
        const QByteArray vLower = "lower";
        const QByteArray vCon = "device-safe";

        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("npc:1.state"), reinterpret_cast<const uint8_t*>(v1.constData()), uint32_t(v1.size())) == 1);
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("npc:2.order"), reinterpret_cast<const uint8_t*>(v2.constData()), uint32_t(v2.size())) == 1);
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("Case:Key"), reinterpret_cast<const uint8_t*>(vUpper.constData()), uint32_t(vUpper.size())) == 1);
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("case:key"), reinterpret_cast<const uint8_t*>(vLower.constData()), uint32_t(vLower.size())) == 1);
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("CON"), reinterpret_cast<const uint8_t*>(vCon.constData()), uint32_t(vCon.size())) == 1);
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("empty.key"), nullptr, 0) == 1);
        CHECK(st.set(QStringLiteral("mod-b"), QStringLiteral("npc:1.state"), reinterpret_cast<const uint8_t*>("secret"), 6) == 1);

        // Flush mod-a and confirm zero leftover temp files.
        st.flush(QStringLiteral("mod-a"));
        CHECK(!hasTempFiles(QDir(root.filePath(QStringLiteral("mod-a")))));

        // Isolation: mod-a cannot read/list/del mod-b's key, and mod-b sees only its own.
        char listBuf[4 * 128] = {};
        CHECK(st.list(QStringLiteral("mod-b"), QStringLiteral("npc:"), listBuf, 128, 4) == 1);
        CHECK(std::strcmp(listBuf, "npc:1.state") == 0);
        uint8_t buf[64] = {};
        CHECK(st.get(QStringLiteral("mod-b"), QStringLiteral("npc:2.order"), buf, sizeof(buf)) == 0);
        CHECK(st.del(QStringLiteral("mod-b"), QStringLiteral("npc:2.order")) == 0);

        // Overwrite existing key and stopMod (must flush before returning).
        const QByteArray v1New = "captain-met-twice";
        CHECK(st.set(QStringLiteral("mod-a"), QStringLiteral("npc:1.state"), reinterpret_cast<const uint8_t*>(v1New.constData()), uint32_t(v1New.size())) == 1);
        st.stopMod(QStringLiteral("mod-a"));
        CHECK(!hasTempFiles(QDir(root.filePath(QStringLiteral("mod-a")))));
        // Destructor flushes mod-b atomically.
    }

    // Reopen fresh Storage from disk and confirm persistence.
    Storage reopened(root);
    uint8_t out[64] = {};
    CHECK(reopened.get(QStringLiteral("mod-a"), QStringLiteral("npc:1.state"), nullptr, 0) == 17);
    const uint32_t n1 = reopened.get(QStringLiteral("mod-a"), QStringLiteral("npc:1.state"), out, sizeof(out));
    CHECK(n1 == 17 && std::memcmp(out, "captain-met-twice", 17) == 0);

    CHECK(reopened.get(QStringLiteral("mod-a"), QStringLiteral("Case:Key"), out, sizeof(out)) == 5 && std::memcmp(out, "UPPER", 5) == 0);
    CHECK(reopened.get(QStringLiteral("mod-a"), QStringLiteral("case:key"), out, sizeof(out)) == 5 && std::memcmp(out, "lower", 5) == 0);
    CHECK(reopened.get(QStringLiteral("mod-a"), QStringLiteral("CON"), out, sizeof(out)) == 11 && std::memcmp(out, "device-safe", 11) == 0);

    char names[8 * 128] = {};
    CHECK(reopened.list(QStringLiteral("mod-a"), QStringLiteral("npc:"), names, 128, 8) == 2);
    CHECK(std::strcmp(names, "npc:1.state") == 0);
    CHECK(std::strcmp(names + 128, "npc:2.order") == 0);
    CHECK(reopened.list(QStringLiteral("mod-a"), QStringLiteral("empty."), names, 128, 8) == 1);

    // Mod B flushed cleanly in destructor.
    CHECK(reopened.get(QStringLiteral("mod-b"), QStringLiteral("npc:1.state"), out, sizeof(out)) == 6 && std::memcmp(out, "secret", 6) == 0);
    CHECK(!hasTempFiles(QDir(root.filePath(QStringLiteral("mod-b")))));

    // Delete persists across reopen.
    CHECK(reopened.del(QStringLiteral("mod-a"), QStringLiteral("npc:2.order")) == 1);
    CHECK(reopened.del(QStringLiteral("mod-a"), QStringLiteral("npc:2.order")) == 0);
    reopened.flush(QStringLiteral("mod-a"));

    Storage reopened2(root);
    CHECK(reopened2.get(QStringLiteral("mod-a"), QStringLiteral("npc:2.order"), out, sizeof(out)) == 0);
    CHECK(reopened2.list(QStringLiteral("mod-a"), QStringLiteral("npc:"), names, 128, 8) == 1);
}

TEST(t3_storage_rejects_bad_keys_modids_and_quotas)
{
    QTemporaryDir tmp;
    const QDir root(QDir(tmp.path()).filePath(QStringLiteral("storage")));
    Storage uninit;
    const uint8_t byte = 42;
    CHECK(uninit.set(QStringLiteral("mod-a"), QStringLiteral("k"), &byte, 1) == 0);

    Storage st(root);

    // Rejected keys.
    const QString badKeys[] = {
        QStringLiteral("../escape"),
        QStringLiteral("a/b"),
        QStringLiteral("a\\b"),
        QString::fromLatin1("bad\0key", 7),
        QString(),
        QString(97, QLatin1Char('a')),
        QStringLiteral("a..b"),
        QStringLiteral("has space"),
    };
    for (const QString& k : badKeys)
        CHECK(st.set(QStringLiteral("mod-a"), k, &byte, 1) == 0);

    // 96-char key allowed.
    const QString key96(96, QLatin1Char('k'));
    CHECK(st.set(QStringLiteral("mod-a"), key96, &byte, 1) == 1);

    // Rejected modIds (including uppercase, underscore, too short/long, and reserved names).
    const QString badMods[] = {
        QString(),
        QStringLiteral("a"),
        QString(41, QLatin1Char('a')),
        QStringLiteral("Mod-A"),
        QStringLiteral("UPPER"),
        QStringLiteral("mod_under"),
        QStringLiteral("../escape"),
        QStringLiteral("a/b"),
        QStringLiteral("a\\b"),
        QStringLiteral("bad.mod"),
        QStringLiteral("a:b"),
        QString::fromLatin1("a\0b", 3),
        QStringLiteral("CON"),
    };
    for (const QString& m : badMods)
        CHECK(st.set(m, QStringLiteral("ok"), &byte, 1) == 0);

    // Per-key limit: 524288 allowed, 524289 rejected.
    std::vector<uint8_t> big(Storage::kMaxKeyBytes + 1, 0x5Au);
    CHECK(st.set(QStringLiteral("mod-size"), QStringLiteral("too-big"), big.data(), Storage::kMaxKeyBytes + 1) == 0);
    CHECK(st.set(QStringLiteral("mod-size"), QStringLiteral("max-0"), big.data(), Storage::kMaxKeyBytes) == 1);

    // Total limit: 16 * 524288 == 8388608 allowed; +1 byte rejected; updating existing key uses net delta!
    for (int i = 1; i < 16; ++i)
        CHECK(st.set(QStringLiteral("mod-size"), QStringLiteral("max-%1").arg(i), big.data(), Storage::kMaxKeyBytes) == 1);
    CHECK(st.set(QStringLiteral("mod-size"), QStringLiteral("overflow"), &byte, 1) == 0);
    // Overwrite max-0 with full 524288 bytes -> net delta 0 -> MUST succeed!
    std::fill(big.begin(), big.begin() + 16, uint8_t(0x77u));
    CHECK(st.set(QStringLiteral("mod-size"), QStringLiteral("max-0"), big.data(), Storage::kMaxKeyBytes) == 1);
    uint8_t checkHead[16] = {};
    CHECK(st.get(QStringLiteral("mod-size"), QStringLiteral("max-0"), checkHead, sizeof(checkHead)) == 16);
    CHECK(checkHead[0] == 0x77u);
    st.stopMod(QStringLiteral("mod-size"));

    // Key count limit: 1024 allowed, 1025th rejected; updating one of the 1024 still succeeds.
    for (uint32_t i = 0; i < Storage::kMaxKeys; ++i)
        CHECK(st.set(QStringLiteral("mod-keys"), QStringLiteral("k%1").arg(i), &byte, 1) == 1);
    CHECK(st.set(QStringLiteral("mod-keys"), QStringLiteral("k1024"), &byte, 1) == 0);
    CHECK(st.set(QStringLiteral("mod-keys"), QStringLiteral("k0"), &byte, 1) == 1);
    st.stopMod(QStringLiteral("mod-keys"));
    CHECK(!hasTempFiles(QDir(root.filePath(QStringLiteral("mod-keys")))));
}

TEST(t3_loader_api13_gating_dispatch_and_stop_flush)
{
    g_t3ActorsShipDraw = 0;
    g_t3ActorsWorldTick = 0;
    g_t3ActorsBuildingDraw = 0;
    g_t3LastBuilding = 0;
    g_t3ActorsStopCount = 0;
    g_t3CrashOnShipDraw = false;
    g_t3UiEvents.clear();
    g_t3EventsOnlyCount = 0;

    // Verify Host allows osm_ship_pace for UseActors without UseEffects.
    {
        QStringList hostLogs;
        Manifest mActorsOnly;
        mActorsOnly.id = QStringLiteral("actors-pace");
        mActorsOnly.uses = UseActors;
        Host::Needs needs;
        needs.log = [&](const QString& line) { hostLogs << line; };
        Host host(mActorsOnly, std::move(needs));
        const OsmHost& api = *host.table();
        api.ship_pace(api.self, 1, 30);
        CHECK(host.shipPaceOf(1) == 30u);
        CHECK(hostLogs.isEmpty());
    }

    QTemporaryDir tmp;
    const QDir hookDir(tmp.path());
    QStringList logs;
    Loader loader(noGameBinding(), hookDir, [&](const QString& line) { logs << line; });

    OsmMod base = {};
    base.size = sizeof(base);
    base.start = t3NoopStart;
    base.stop = t3NoopStop;
    base.display_open = t3NoopOpen;
    base.display_close = t3NoopClose;
    base.display_draw = t3NoopDraw;
    base.event = t3NoopEvent;

    Manifest mActors;
    mActors.id = QStringLiteral("actors-mod");
    mActors.uses = UseActors;
    OsmMod cActors = base;
    cActors.stop = t3ActorsStop;
    cActors.ship_draw = t3ActorsShipDraw;
    cActors.world_tick = t3ActorsWorldTick;
    cActors.building_draw = t3ActorsBuildingDraw;
    loader.registerModForTest(mActors, cActors);

    Manifest mUi;
    mUi.id = QStringLiteral("ui-mod");
    mUi.uses = UseUi;
    OsmMod cUi = base;
    cUi.event = t3UiEvent;
    loader.registerModForTest(mUi, cUi);

    Manifest mEvents;
    mEvents.id = QStringLiteral("events-mod");
    mEvents.uses = UseEvents;
    OsmMod cEvents = base;
    cEvents.event = t3EventsOnly;
    loader.registerModForTest(mEvents, cEvents);

    loader.shipDraw(1, 1.0, true, false);
    loader.worldTick(1.0);
    loader.buildingDraw(77, 1.0);
    CHECK(g_t3ActorsShipDraw == 1);
    CHECK(g_t3ActorsWorldTick == 1);
    CHECK(g_t3ActorsBuildingDraw == 1 && g_t3LastBuilding == 77u);

    // Fail-closed: ownerless dispatchUiEvent drops silently without broadcasting to UseUi mods.
    loader.dispatchUiEvent(OSM_EVENT_INTERACT, 42u, 0u);
    loader.dispatchUiEvent(OSM_EVENT_UI_CHOICE, 42u, 3u);
    CHECK(g_t3EventsOnlyCount == 0 && g_t3UiEvents.isEmpty());

    loader.dispatchUiEvent(QStringLiteral("ui-mod"), OSM_EVENT_INTERACT, 42u, 0u);
    loader.dispatchUiEvent(QStringLiteral("ui-mod"), OSM_EVENT_UI_CHOICE, 42u, 3u);
    loader.dispatchUiEvent(QStringLiteral("ui-mod"), OSM_EVENT_ALERT, 42u, 0u); // ignored: not a UI event
    CHECK(g_t3EventsOnlyCount == 0);
    CHECK(g_t3UiEvents.size() == 2);
    if (g_t3UiEvents.size() == 2) {
        CHECK(g_t3UiEvents[0].kind == OSM_EVENT_INTERACT && g_t3UiEvents[0].part == 42u && g_t3UiEvents[0].contact == 42u);
        CHECK(g_t3UiEvents[1].kind == OSM_EVENT_UI_CHOICE && g_t3UiEvents[1].part == 42u && g_t3UiEvents[1].contact == 42u && g_t3UiEvents[1].value == 3.f);
    }

    // Write via loader storage and stopMod -> must flush atomically and halt callbacks.
    const QByteArray payload = "saved-before-stop";
    CHECK(loader.storage()->set(QStringLiteral("actors-mod"), QStringLiteral("state"),
                                  reinterpret_cast<const uint8_t*>(payload.constData()), uint32_t(payload.size())) == 1);
    loader.stopMod(QStringLiteral("actors-mod"));
    CHECK(g_t3ActorsStopCount == 1);
    CHECK(!loader.running().contains(QStringLiteral("actors-mod")));

    // Fresh Storage sees the flushed value immediately without destroying Loader.
    Storage checkDisk(QDir(hookDir.filePath(QStringLiteral("storage"))));
    uint8_t diskBuf[64] = {};
    CHECK(checkDisk.get(QStringLiteral("actors-mod"), QStringLiteral("state"), diskBuf, sizeof(diskBuf)) == uint32_t(payload.size()));
    CHECK(std::memcmp(diskBuf, payload.constData(), size_t(payload.size())) == 0);

    // Stopped mod no longer ticks.
    loader.shipDraw(1, 2.0, true, false);
    loader.worldTick(2.0);
    loader.buildingDraw(77, 2.0);
    CHECK(g_t3ActorsShipDraw == 1 && g_t3ActorsWorldTick == 1 && g_t3ActorsBuildingDraw == 1);

    // Crash inside shipDraw flushes storage for crashing mod.
    Manifest mCrash;
    mCrash.id = QStringLiteral("crash-mod");
    mCrash.uses = UseActors | UseStorage;
    OsmMod cCrash = base;
    cCrash.ship_draw = t3ActorsShipDraw;
    loader.registerModForTest(mCrash, cCrash);
    CHECK(loader.storage()->set(QStringLiteral("crash-mod"), QStringLiteral("k"),
                                  reinterpret_cast<const uint8_t*>("ok"), 2) == 1);
    g_t3CrashOnShipDraw = true;
    loader.shipDraw(1, 3.0, true, false);
    g_t3CrashOnShipDraw = false;
    CHECK(!loader.running().contains(QStringLiteral("crash-mod")));
    Storage checkCrash(QDir(hookDir.filePath(QStringLiteral("storage"))));
    CHECK(checkCrash.get(QStringLiteral("crash-mod"), QStringLiteral("k"), diskBuf, sizeof(diskBuf)) == 2);
    CHECK(std::memcmp(diskBuf, "ok", 2) == 0);

    loader.stop();

    // Loader::start enforces default_enabled: false across empty, on[], and on[]+off[] mods.json states.
    const QByteArray testModsEnv = qgetenv("TEST_MODS");
    const QDir builtGood(QDir(testModsEnv.isEmpty() ? check::repo() + QStringLiteral("/hook/build/test-mods")
                                                    : QString::fromLocal8Bit(testModsEnv)).filePath(QStringLiteral("good")));
    QTemporaryDir optDir;
    const QDir optHook(optDir.path());
    const QDir optMods(optHook.filePath(QStringLiteral("mods")));
    const QDir goodCopy(optMods.filePath(QStringLiteral("good")));
    QDir().mkpath(goodCopy.path());
    const QStringList goodFiles = builtGood.entryList(QDir::Files);
    CHECK(!goodFiles.isEmpty());
    for (const QString& f : goodFiles)
        QFile::copy(builtGood.filePath(f), goodCopy.filePath(f));
    QFile goodManifestFile(goodCopy.filePath(QStringLiteral("mod.json")));
    CHECK(goodManifestFile.open(QIODevice::ReadOnly));
    QJsonObject optManifest = QJsonDocument::fromJson(goodManifestFile.readAll()).object();
    goodManifestFile.close();
    optManifest.insert(QStringLiteral("default_enabled"), false);
    writeBytes(goodCopy.filePath(QStringLiteral("mod.json")), QJsonDocument(optManifest).toJson());

    {
        Loader optLoader(noGameBinding(), optHook, [&](const QString&) {});
        optLoader.start(optMods);
        CHECK(optLoader.running().isEmpty());
        const QVector<ui::ModEntry> entries = optLoader.modEntries();
        CHECK(entries.size() == 1 && entries[0].id == QLatin1String("good") && !entries[0].enabled);
        optLoader.stop();
    }
    writeBytes(optHook.filePath(QStringLiteral("mods.json")), QByteArrayLiteral(R"({"on":["good"]})"));
    {
        Loader optLoader(noGameBinding(), optHook, [&](const QString&) {});
        optLoader.start(optMods);
        CHECK(optLoader.running() == QStringList{QStringLiteral("good")});
        const QVector<ui::ModEntry> entries = optLoader.modEntries();
        CHECK(entries.size() == 1 && entries[0].id == QLatin1String("good") && entries[0].enabled);
        optLoader.stop();
    }
    writeBytes(optHook.filePath(QStringLiteral("mods.json")), QByteArrayLiteral(R"({"on":["good"],"off":["good"]})"));
    {
        Loader optLoader(noGameBinding(), optHook, [&](const QString&) {});
        optLoader.start(optMods);
        CHECK(optLoader.running().isEmpty());
        const QVector<ui::ModEntry> entries = optLoader.modEntries();
        CHECK(entries.size() == 1 && entries[0].id == QLatin1String("good") && !entries[0].enabled);
        optLoader.stop();
    }
}

namespace {

QVector<OsmEvent> g_ownerEventsA;
QVector<OsmEvent> g_ownerEventsB;

void tOwnerEventA(OsmShip, const OsmEvent* e)
{
    if (e)
        g_ownerEventsA.append(*e);
}

void tOwnerEventB(OsmShip, const OsmEvent* e)
{
    if (e)
        g_ownerEventsB.append(*e);
}

struct MockPromptView
{
    char pad[32] = {};
    QReadWriteLock lock;
    QString prompt;
};

bool sendTestKey(QObject* target, int qtKey)
{
    QKeyEvent press(QEvent::KeyPress, qtKey, Qt::NoModifier);
    press.setAccepted(false);
    return QCoreApplication::sendEvent(target, &press) && press.isAccepted();
}

QByteArray makeTinyWav()
{
    const uint32_t sampleRate = 22050u;
    const uint32_t frames = 2205u;
    const uint32_t dataBytes = frames * 2u;
    const uint32_t riffSize = 36u + dataBytes;
    const uint32_t fmtLen = 16u;
    const uint16_t audioFmt = 1u;
    const uint16_t channels = 1u;
    const uint32_t byteRate = sampleRate * 2u;
    const uint16_t blockAlign = 2u;
    const uint16_t bits = 16u;
    QByteArray out(int(44u + dataBytes), '\0');
    char* p = out.data();
    std::memcpy(p + 0, "RIFF", 4);
    std::memcpy(p + 4, &riffSize, 4);
    std::memcpy(p + 8, "WAVEfmt ", 8);
    std::memcpy(p + 16, &fmtLen, 4);
    std::memcpy(p + 20, &audioFmt, 2);
    std::memcpy(p + 22, &channels, 2);
    std::memcpy(p + 24, &sampleRate, 4);
    std::memcpy(p + 28, &byteRate, 4);
    std::memcpy(p + 32, &blockAlign, 2);
    std::memcpy(p + 34, &bits, 2);
    std::memcpy(p + 36, "data", 4);
    std::memcpy(p + 40, &dataBytes, 4);
    return out;
}

} // namespace

TEST(api13_lifecycle_wiring_hidden_owner_routing_world_audio_and_anchors)
{
    // 1. Manifest captures objects[].tag.prefix strictly for runtime_hidden == true.
    QJsonObject mJson = QJsonDocument::fromJson(baseModManifest(QStringLiteral("hidden-mod"))).object();
    mJson.insert(QStringLiteral("objects"), QJsonArray{
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("zone-a")},
            {QStringLiteral("name"), QStringLiteral("Zone A")},
            {QStringLiteral("description"), QStringLiteral("Hidden marker.")},
            {QStringLiteral("category"), QStringLiteral("utility")},
            {QStringLiteral("icon"), QStringLiteral("marker")},
            {QStringLiteral("runtime_hidden"), true},
            {QStringLiteral("gizmo"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("pin")}}},
            {QStringLiteral("tag"), QJsonObject{
                {QStringLiteral("family"), QStringLiteral("custom")},
                {QStringLiteral("prefix"), QStringLiteral("#osm1-x-hidden-mod-zone")},
                {QStringLiteral("format"), QStringLiteral("#osm1-x-hidden-mod-zone-r{r}")},
            }},
        },
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("prop-b")},
            {QStringLiteral("name"), QStringLiteral("Prop B")},
            {QStringLiteral("description"), QStringLiteral("Visible marker.")},
            {QStringLiteral("category"), QStringLiteral("utility")},
            {QStringLiteral("icon"), QStringLiteral("marker")},
            {QStringLiteral("runtime_hidden"), false},
            {QStringLiteral("gizmo"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("pin")}}},
            {QStringLiteral("tag"), QJsonObject{
                {QStringLiteral("family"), QStringLiteral("custom")},
                {QStringLiteral("prefix"), QStringLiteral("#osm1-x-hidden-mod-prop")},
                {QStringLiteral("format"), QStringLiteral("#osm1-x-hidden-mod-prop")},
            }},
        },
    });
    QString why;
    const auto parsed = readManifest(QJsonDocument(mJson).toJson(), &why);
    CHECK(parsed.has_value());
    if (parsed)
        CHECK(parsed->runtimeHiddenPrefixes == QStringList{QStringLiteral("#osm1-x-hidden-mod-zone")});

    // Reject runtime_hidden: true on non-custom families (e.g. display with broad prefix "#").
    QJsonObject badRhFamily = QJsonDocument::fromJson(baseModManifest(QStringLiteral("bad-rh"))).object();
    badRhFamily.insert(QStringLiteral("objects"), QJsonArray{
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("broad-hide")},
            {QStringLiteral("name"), QStringLiteral("Broad Hide")},
            {QStringLiteral("description"), QStringLiteral("Must be rejected.")},
            {QStringLiteral("category"), QStringLiteral("utility")},
            {QStringLiteral("icon"), QStringLiteral("marker")},
            {QStringLiteral("runtime_hidden"), true},
            {QStringLiteral("gizmo"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("pin")}}},
            {QStringLiteral("tag"), QJsonObject{
                {QStringLiteral("family"), QStringLiteral("display")},
                {QStringLiteral("prefix"), QStringLiteral("#")},
                {QStringLiteral("format"), QStringLiteral("#osm1-")},
            }},
        },
    });
    CHECK(!readManifest(QJsonDocument(badRhFamily).toJson(), &why) && why.contains(QStringLiteral("runtime_hidden")));

    // 2. Loader forwards runtimeHiddenPrefixes to ship::runtimeHiddenPrefixes() and clears on stopMod/stop.
    QTemporaryDir dir;
    Loader loader(noGameBinding(), QDir(dir.path()), [&](const QString&) {});
    g_ownerEventsA.clear();
    g_ownerEventsB.clear();

    OsmMod base = {};
    base.size = sizeof(base);
    OsmMod callsA = base;
    callsA.event = tOwnerEventA;
    OsmMod callsB = base;
    callsB.event = tOwnerEventB;

    Manifest mA;
    mA.id = QStringLiteral("ui-owner-a");
    mA.uses = UseUi | UseActors;
    mA.runtimeHiddenPrefixes = QStringList{QStringLiteral("#osm1-x-ui-owner-a-zone")};
    Manifest mB;
    mB.id = QStringLiteral("ui-owner-b");
    mB.uses = UseUi;
    mB.runtimeHiddenPrefixes = QStringList{QStringLiteral("#osm1-x-ui-owner-b-wp")};
    loader.registerModForTest(mA, callsA);
    loader.registerModForTest(mB, callsB);
    CHECK(ship::runtimeHiddenPrefixes().contains(QStringLiteral("#osm1-x-ui-owner-a-zone")));
    CHECK(ship::runtimeHiddenPrefixes().contains(QStringLiteral("#osm1-x-ui-owner-b-wp")));

    loader.stopMod(QStringLiteral("ui-owner-b"));
    CHECK(ship::runtimeHiddenPrefixes().contains(QStringLiteral("#osm1-x-ui-owner-a-zone")));
    CHECK(!ship::runtimeHiddenPrefixes().contains(QStringLiteral("#osm1-x-ui-owner-b-wp")));

    // 3. PlayerInput hooks wired by Loader route E, 1-4, Esc, B, and auto-dismiss strictly to owning mod.
    loader.registerModForTest(mB, callsB);
    QObject watched;
    MockPromptView view;
    loader.playerInput()->setInteractPromptOffsetsForTest(int(offsetof(MockPromptView, lock)),
                                                          int(offsetof(MockPromptView, prompt)));
    loader.playerInput()->installEventFilterOn(&watched);
    loader.playerInput()->onRenderInteractPrompt(&view);

    loader.npcHud()->setPrompt(QStringLiteral("ui-owner-a"), 77u, QStringLiteral("E"), QStringLiteral("Talk"));
    CHECK(sendTestKey(&watched, Qt::Key_E));
    CHECK(sendTestKey(&watched, Qt::Key_B));
    CHECK(g_ownerEventsA.size() == 2 && g_ownerEventsB.isEmpty());
    CHECK(g_ownerEventsA[0].kind == OSM_EVENT_INTERACT && g_ownerEventsA[0].contact == 77u);
    CHECK(g_ownerEventsA[1].kind == OSM_EVENT_INTERACT && g_ownerEventsA[1].contact == 77u);

    OsmDialogueCard card = {};
    card.size = sizeof(card);
    card.actor_id = 77u;
    std::strcpy(card.speaker, "Chief");
    std::strcpy(card.body, "Hello");
    card.choice_count = 2u;
    std::strcpy(card.choices[0], "Yes");
    std::strcpy(card.choices[1], "No");
    CHECK(loader.npcHud()->openCard(QStringLiteral("ui-owner-a"), &card) != 0u);
    CHECK(sendTestKey(&watched, Qt::Key_2));
    CHECK(sendTestKey(&watched, Qt::Key_Escape));
    CHECK(g_ownerEventsA.size() == 4 && g_ownerEventsB.isEmpty());
    CHECK(g_ownerEventsA[2].kind == OSM_EVENT_UI_CHOICE && g_ownerEventsA[2].value == 2.f);
    CHECK(g_ownerEventsA[3].kind == OSM_EVENT_UI_CHOICE && g_ownerEventsA[3].value == 0.f);

    // actor_id == 0 card routes Esc UI_CHOICE(0) strictly to owning mod; ownerless dispatch drops silently.
    OsmDialogueCard zeroActorCard = {};
    zeroActorCard.size = sizeof(zeroActorCard);
    zeroActorCard.actor_id = 0u;
    std::strcpy(zeroActorCard.speaker, "PA System");
    std::strcpy(zeroActorCard.body, "Docking complete.");
    CHECK(loader.npcHud()->openCard(QStringLiteral("ui-owner-a"), &zeroActorCard) != 0u);
    CHECK(sendTestKey(&watched, Qt::Key_Escape));
    CHECK(g_ownerEventsA.size() == 5 && g_ownerEventsB.isEmpty());
    CHECK(g_ownerEventsA[4].kind == OSM_EVENT_UI_CHOICE && g_ownerEventsA[4].contact == 0u && g_ownerEventsA[4].value == 0.f);
    loader.dispatchUiEvent(OSM_EVENT_UI_CHOICE, 0u, 0u);
    loader.dispatchUiEvent(QString(), OSM_EVENT_INTERACT, 77u, 0u);
    CHECK(g_ownerEventsA.size() == 5 && g_ownerEventsB.isEmpty());

    // Auto-dismiss routes exclusively to owning mod.
    const float npcPos[3] = {10.f, 0.f, 0.f};
    loader.npcHud()->setActorAnchorForMod(QStringLiteral("ui-owner-a"), 77u, npcPos, QStringLiteral("1:1"));
    CHECK(loader.npcHud()->openCard(QStringLiteral("ui-owner-a"), &card) != 0u);
    OsmPlayerView pv = {};
    pv.size = sizeof(pv);
    pv.pos[0] = 40.f;
    loader.playerInput()->updatePlayerView(pv);
    loader.playerInput()->evaluateAutoDismiss();
    CHECK(!loader.npcHud()->hasActiveCard());
    CHECK(g_ownerEventsA.size() == 6 && g_ownerEventsB.isEmpty());
    CHECK(g_ownerEventsA[5].kind == OSM_EVENT_UI_CHOICE && g_ownerEventsA[5].value == 0.f);

    // 4. Audio::setFrameMatrix / playIn supports OSM_FRAME_WORLD handle 0.
    game::Audio audio;
    const QByteArray wav = makeTinyWav();
    const OsmSound snd = audio.loadBytes(QStringLiteral("wmod"), QStringLiteral("wmod"), QStringLiteral("t.wav"), wav, OSM_AUDIO_SFX);
    CHECK(snd != 0u);
    const double worldMat[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        10, 20, 30, 1,
    };
    audio.setFrameMatrix(OSM_FRAME_WORLD, 0u, worldMat);
    const float localAt[3] = {1.f, 2.f, 3.f};
    const uint32_t voice = audio.playIn(QStringLiteral("wmod"), snd, OSM_FRAME_WORLD, 0u, localAt, 1.f, 1.f, 0u);
    float outPos[3] = {};
    CHECK(voice != 0u && audio.lastVoicePosition(voice, outPos));
    CHECK(std::fabs(outPos[0] - 11.f) < 1e-4f && std::fabs(outPos[1] - 22.f) < 1e-4f && std::fabs(outPos[2] - 33.f) < 1e-4f);

    // 5. Host::actors_submit populates mod-scoped NpcHud actor anchors, rejects invalid instances,
    //    and isolates UseActors-only mods from clobbering another mod's anchor for the same actor_id.
    draw::Actors actors;
    draw::NpcHud hud;
    Host::Needs needsA;
    needsA.actors = &actors;
    needsA.npcHud = &hud;
    Host host(mA, std::move(needsA));
    Manifest mActorsOnly;
    mActorsOnly.id = QStringLiteral("actors-only-c");
    mActorsOnly.uses = UseActors;
    Host::Needs needsC;
    needsC.actors = &actors;
    needsC.npcHud = &hud;
    Host hostC(mActorsOnly, std::move(needsC));
    OsmArchetypeDesc ad = {};
    std::strcpy(ad.species_key, "human");
    const OsmArchetype arch = host.table()->archetype_from_species(host.table()->self, &ad);
    const OsmArchetype archC = hostC.table()->archetype_from_species(hostC.table()->self, &ad);
    CHECK(arch != 0u && archC != 0u);
    OsmActorInstance inst = {};
    inst.actor_id = 91u;
    inst.archetype = arch;
    inst.xform[0] = inst.xform[5] = inst.xform[10] = 1.f;
    inst.xform[3] = 5.f;
    inst.xform[7] = 6.f;
    inst.xform[11] = 7.f;
    CHECK(host.table()->actors_submit(host.table()->self, OSM_FRAME_SHIP, 3u, &inst, sizeof(inst), 1u) == 1u);
    // Invalid phase_a == NaN must be rejected and leave anchor untouched.
    OsmActorInstance badInst = inst;
    badInst.xform[3] = 999.f;
    badInst.phase_a = std::numeric_limits<float>::quiet_NaN();
    CHECK(host.table()->actors_submit(host.table()->self, OSM_FRAME_SHIP, 3u, &badInst, sizeof(badInst), 1u) == 0u);
    // UseActors-only mod submitting same actor_id must not clobber ui-owner-a's anchor.
    OsmActorInstance otherInst = inst;
    otherInst.archetype = archC;
    otherInst.xform[3] = 444.f;
    CHECK(hostC.table()->actors_submit(hostC.table()->self, OSM_FRAME_SHIP, 3u, &otherInst, sizeof(otherInst), 1u) == 1u);
    CHECK(hud.speechBubble(mA.id, 91u, QStringLiteral("Anchored"), 4.f, 0u) != 0u);
    const auto bubbles = hud.liveBubbles();
    // Human proxy archetype defaults to headPivot[2] = 4.6, bodyScale = 1.0 -> head-top lift = 4.6 + 1.4 = 6.0.
    const float expectedHeadTop = 6.0f;
    CHECK(bubbles.size() == 1 && bubbles[0].hasPos &&
          std::fabs(bubbles[0].pos[0] - 5.f) < 1e-4f &&
          std::fabs(bubbles[0].pos[1] - 6.f) < 1e-4f &&
          std::fabs(bubbles[0].pos[2] - (7.f + expectedHeadTop)) < 1e-4f);

    // 6. Loader::stop clears runtimeHiddenPrefixes, PlayerInput binding (no re-install on later prompt), and hooks.
    loader.stop();
    CHECK(ship::runtimeHiddenPrefixes().isEmpty());
    loader.playerInput()->onRenderInteractPrompt(&view);
    CHECK(!sendTestKey(&watched, Qt::Key_E));
    CHECK(g_ownerEventsA.size() == 6 && g_ownerEventsB.isEmpty());
}
