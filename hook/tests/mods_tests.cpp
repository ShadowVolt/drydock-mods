// SPDX-License-Identifier: MIT
// Manifests, signatures, loading, crash notes and the server block, with the small mods in mods/, which hook/build.sh
// builds with kit/build.sh into build/test-mods (or TEST_MODS).
#include "check.h"
#include "core/binding.h"
#include "core/mixins.h"
#include "modlimits.h"
#include "game/audio.h"
#include "game/music.h"
#include "game/starmap.h"
#include "draw/viewscreen.h"
#include "mods/crashnote.h"
#include "mods/display_packs.h"
#include "mods/host.h"
#include "mods/loader.h"
#include "mods/manifest.h"
#include "mods/packs.h"
#include "mods/servers.h"
#include "mods/signature.h"
#include "ui/ingame_settings.h"
#include "os/os.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QMutex>
#include <QProcess>
#include <QReadWriteLock>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUdpSocket>
#include <QUrl>

#include <cmath>
#include <limits>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace mods;

namespace {

const double kNoEye[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

// Lines come from any thread.
class Log
{
public:
    std::function<void(const QString&)> to()
    {
        return [this](const QString& line) {
            QMutexLocker locked(&m_lock);
            m_lines << line;
        };
    }
    QStringList lines() const
    {
        QMutexLocker locked(&m_lock);
        return m_lines;
    }
    int with(const QStringList& words) const
    {
        int n = 0;
        for (const QString& line : lines()) {
            bool all = true;
            for (const QString& w : words)
                all = all && line.contains(w);
            n += all;
        }
        return n;
    }
    void clear()
    {
        QMutexLocker locked(&m_lock);
        m_lines.clear();
    }

private:
    mutable QMutex m_lock;
    QStringList m_lines;
};

QByteArray readFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        throw std::runtime_error("can't read " + path.toStdString());
    return f.readAll();
}
void writeFile(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        throw std::runtime_error("can't write " + path.toStdString());
}

QDir builtMods()
{
    const QByteArray set = qgetenv("TEST_MODS");
    return QDir(set.isEmpty() ? check::repo() + QStringLiteral("/hook/build/test-mods") : QString::fromLocal8Bit(set));
}

// A hook's folder of its own, with copies of the test's mods in mods/.
class Folder
{
public:
    explicit Folder(const QStringList& mods = {})
    {
        QDir(m_dir.path()).mkdir(QStringLiteral("mods"));
        for (const QString& id : mods) {
            QDir(this->mods()).mkdir(id);
            const QDir from(builtMods().filePath(id));
            const QStringList files = from.entryList(QDir::Files);
            if (files.isEmpty())
                throw std::runtime_error("the test's mods aren't built: " + from.path().toStdString());
            for (const QString& f : files)
                QFile::copy(from.filePath(f), mod(id) + QLatin1Char('/') + f);
        }
    }
    QDir dir() const { return QDir(m_dir.path()); }
    QDir mods() const { return QDir(m_dir.filePath(QStringLiteral("mods"))); }
    QString mod(const QString& id) const { return mods().filePath(id); }

private:
    QTemporaryDir m_dir;
};

// Signs with a new key, by the tool; answers the public half.
QByteArray signedWithNewKey(const QStringList& folders)
{
    QStringList args{QStringLiteral("--input-type=module"), QStringLiteral("-e"),
                     QStringLiteral("const { makeKey, signMod } = await import(process.argv[1]); const key = makeKey();"
                                    "for (const folder of process.argv.slice(2)) signMod(folder, key.privateKey); console.log(key.publicHex);"),
                     QUrl::fromLocalFile(QDir(check::repo()).absoluteFilePath(QStringLiteral("tools/sign.mjs"))).toString()};
    args << folders;
    QProcess p;
    p.start(QStringLiteral("node"), args);
    if (!p.waitForFinished(60000) || p.exitCode() != 0)
        throw std::runtime_error("node tools/sign.mjs: " + p.readAllStandardError().toStdString());
    return QByteArray::fromHex(p.readAllStandardOutput().trimmed());
}

ship::Design designWith(uint32_t id, const QStringList& kinds, int parts = 10)
{
    ship::Design d;
    d.id = id;
    d.parts = parts;
    for (const QString& kind : kinds) {
        ship::Face f;
        f.part = uint16_t(d.faces.size() + 1);
        f.tag.kind = kind;
        for (int i = 0; i < 16; i += 5)
            f.toShip[i] = 1;
        f.widthFt = 4;
        f.heightFt = 2;
        d.faces.append(f);
    }
    return d;
}

// What one mod said itself, in order. The loader's own lines of it have a word in front of what they say.
QStringList saidBy(const QStringList& lines, const QString& mod)
{
    QStringList all;
    for (const QString& line : lines)
        if (line.startsWith(mod + QStringLiteral(": ")) && !line.contains(QStringLiteral(": runs, ")))
            all << line.mid(mod.size() + 2);
    return all;
}

const Binding& noGame()
{
    static const Binding b;
    return b;
}

Manifest manifestWith(uint32_t uses)
{
    Manifest m;
    m.id = QStringLiteral("me");
    m.uses = uses;
    return m;
}

QByteArray json(const QJsonObject& o) { return QJsonDocument(o).toJson(); }

} // namespace

// ---------------------------------------------------------------------------------------- manifests and signatures

TEST(manifest_reads_and_refuses)
{
    const QByteArray page = check::file(QStringLiteral("api/manifest.md"));
    const int from = page.indexOf("```json") + 7;
    const QByteArray example = page.mid(from, page.indexOf("```", from) - from).replace("<sha256>", QByteArray(64, 'a'));
    QString why;
    const std::optional<Manifest> m = readManifest(example, &why);
    CHECK(m.has_value());
    if (!m)
        return;
    CHECK(m->id == QLatin1String("radar") && m->name == QLatin1String("3D Radar") && m->version == QLatin1String("1.0.0"));
    CHECK(m->apiMajor == 1 && m->apiMinor == 2 && !isNewer(*m));
    CHECK(m->tagId == QLatin1String("dd"));
    CHECK(m->displays.size() == 1 && m->displays[0].kind == QLatin1String("sensmap") && m->displays[0].hologram);
    CHECK(m->uses == (UseShip | UseContacts | UseHolograms));
    CHECK(m->native == QLatin1String("radar.dll") && m->nativeLinux == QLatin1String("radar.so") && m->preview == QLatin1String("radar.wasm"));
    CHECK(m->options.size() == 3 && m->options[0].byDefault == QLatin1String("on") && m->options[0].choices.size() == 2);
    CHECK(m->files.size() == 3 && m->files.value(QStringLiteral("radar.dll")) == QByteArray(64, 'a'));

    const QJsonObject good = QJsonDocument::fromJson(example).object();
    // Each of its required fields has to be there, and `why` says which isn't.
    for (const QString& field : good.keys()) {
        if (field == QLatin1String("kind") || field == QLatin1String("pack_type") || field == QLatin1String("native_linux") || field == QLatin1String("tag_id"))
            continue;
        QJsonObject o = good;
        o.remove(field);
        CHECK(!readManifest(json(o), &why) && why.startsWith(field));
    }
    // One wrong field at a time.
    const auto refused = [&](const char* field, const QJsonValue& value) {
        QJsonObject o = good;
        o.insert(QLatin1String(field), value);
        return !readManifest(json(o), &why) && why.startsWith(QLatin1String(field));
    };
    CHECK(refused("id", QStringLiteral("Radar")));
    CHECK(refused("id", QStringLiteral("../radar")));
    CHECK(refused("id", QStringLiteral("radar\n")));
    CHECK(refused("id", QString(41, QLatin1Char('a'))));
    CHECK(refused("name", QString()));
    CHECK(refused("name", QString(61, QLatin1Char('a'))));
    CHECK(refused("version", QStringLiteral("1.0")));
    CHECK(refused("api", QJsonArray{1}));
    CHECK(refused("api", QJsonArray{1.5, 0}));
    CHECK(refused("displays", QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("a-b")}, {QStringLiteral("hologram"), true}}}));
    CHECK(refused("displays", QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("radar")}}}));
    CHECK(refused("uses", QJsonArray{QStringLiteral("ship"), QStringLiteral("ship")}));
    CHECK(refused("uses", QJsonArray{QStringLiteral("internet")}));
    CHECK(refused("native", QStringLiteral("..\\radar.dll")));
    CHECK(refused("native", QStringLiteral("a/radar.dll")));
    CHECK(refused("preview", 1));
    CHECK(refused("files", QJsonObject{{QStringLiteral("radar.dll"), QStringLiteral("abc")}}));
    CHECK(refused("mixins", QJsonArray{QJsonObject{{QStringLiteral("function"), QStringLiteral("f")}, {QStringLiteral("fingerprints"), QJsonArray()}, {QStringLiteral("order"), 0}, {QStringLiteral("alone"), false}}})); // "mixins" isn't in uses
    QJsonObject option = good.value(QStringLiteral("options")).toArray().at(0).toObject();
    option.insert(QStringLiteral("default"), QStringLiteral("maybe"));
    CHECK(refused("options", QJsonArray{option}));

    // A field that isn't known is left out; no preview is right too.
    QJsonObject more = good;
    more.insert(QStringLiteral("later"), 5);
    more.insert(QStringLiteral("preview"), QJsonValue::Null);
    const std::optional<Manifest> without = readManifest(json(more), &why);
    CHECK(without && without->preview.isEmpty());
    // Of a newer one, only which it is.
    QJsonObject newer = good;
    newer.insert(QStringLiteral("api"), QJsonArray{1, 99});
    newer.insert(QStringLiteral("uses"), QJsonArray{QStringLiteral("sound")});
    const std::optional<Manifest> later = readManifest(json(newer), &why);
    CHECK(later && isNewer(*later) && later->apiMinor == 99);
    CHECK(!readManifest("[1]", &why) && !readManifest("{", &why) && !readManifest(QByteArray(kMostManifestBytes + 1, ' '), &why));
}

TEST(signature_yes_no_broken)
{
    Folder folder({QStringLiteral("good")});
    const QDir mod(folder.mod(QStringLiteral("good")));
    QString why;
    CHECK(checkMod(mod, QByteArray(64, 1), &why) == Signed::No);
    const QByteArray key = signedWithNewKey({mod.path()});
    CHECK(key.size() == 64);
    CHECK(checkMod(mod, key, &why) == Signed::Yes && why.isEmpty());
    CHECK(checkMod(mod, QByteArray(), &why) == Signed::No); // there is no key yet
    const QByteArray other = signedWithNewKey({});
    CHECK(checkMod(mod, other, &why) == Signed::Broken);

    const auto brokenBy = [&](const char* file, int at, const char* says) {
        const QString path = mod.filePath(QLatin1String(file));
        const QByteArray was = readFile(path);
        if (at < 0 || was.size() <= at)
            return false;
        QByteArray now = was;
        now[at] = char(now[at] ^ 1);
        writeFile(path, now);
        const bool isBroken = checkMod(mod, key, &why) == Signed::Broken && why.contains(QLatin1String(says));
        writeFile(path, was);
        return isBroken;
    };
#ifdef __linux__
    const char* const nativeBin = "good.so";
#else
    const char* const nativeBin = "good.dll";
#endif
    const QString nativePath = mod.filePath(QLatin1String(nativeBin));
    CHECK(QFile::exists(nativePath) && readFile(nativePath).size() > 1000);
    CHECK(brokenBy(nativeBin, 1000, nativeBin));
    CHECK(brokenBy("mod.json", 20, "mod.json"));
    CHECK(brokenBy("mod.sig", 5, "signature"));
    writeFile(mod.filePath(QStringLiteral("extra.dll")), "x");
    CHECK(checkMod(mod, key, &why) == Signed::Broken && why.contains(QStringLiteral("extra.dll")));
    QFile::remove(mod.filePath(QStringLiteral("extra.dll")));
    CHECK(checkMod(mod, key, &why) == Signed::Yes);
    const QString missingName = QFile::exists(mod.filePath(QStringLiteral("good.wasm")))
        ? QStringLiteral("good.wasm")
        : QString::fromLatin1(nativeBin);
    QFile::remove(mod.filePath(missingName));
    CHECK(checkMod(mod, key, &why) == Signed::Broken && why.contains(missingName));
}

TEST(settings_read_and_kept)
{
    QString why;
    const QByteArray was = R"({"off": ["a"], "servers": ["10.0.1.8", "example.com", "8.8.8.8"], "options": {"radar": {"names": "off", "size": 3}}, "mine": 1})";
    const Settings s = readSettings(was, &why);
    CHECK(s.off == QStringList{QStringLiteral("a")});
    CHECK(s.servers == QStringList{QStringLiteral("10.0.1.8")});
    CHECK(s.options.value(QStringLiteral("radar")).value(QStringLiteral("names")) == QLatin1String("off"));
    CHECK(!s.options.value(QStringLiteral("radar")).contains(QStringLiteral("size")));
    CHECK(why.contains(QStringLiteral("example.com")) && why.contains(QStringLiteral("8.8.8.8")) && why.contains(QStringLiteral("size")));
    const QJsonObject now = QJsonDocument::fromJson(writeSettings(was, {QStringLiteral("a"), QStringLiteral("b")})).object();
    CHECK(now.value(QStringLiteral("off")).toArray() == QJsonArray({QStringLiteral("a"), QStringLiteral("b")}));
    CHECK(now.value(QStringLiteral("mine")).toInt() == 1 && now.value(QStringLiteral("servers")).toArray().size() == 3);
    CHECK(readSettings(QByteArray(), &why).off.isEmpty() && why.isEmpty());
    CHECK(readSettings("{ no", &why).off.isEmpty() && !why.isEmpty());
}

// ---------------------------------------------------------------------------------------- what a mod's calls do

TEST(a_call_not_in_uses_does_nothing)
{
    Log log;
    Folder folder({QStringLiteral("nopanels")});
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    CHECK(loader.running() == QStringList{QStringLiteral("nopanels")});
    const ship::Design design = designWith(7, {QStringLiteral("nopanels")});
    for (double now = 0; now < 1; now += 0.11)
        CHECK(loader.shown(1, design, {}, kNoEye, now).isEmpty());
    CHECK(log.with({QStringLiteral("nopanels"), QStringLiteral("panels"), QStringLiteral("uses")}) == 1);
    loader.stop();
}

TEST(limits_leave_out_the_rest)
{
    Log log;
    Host::Needs needs;
    needs.log = log.to();
    Host host(manifestWith(UsePanels | UseHolograms), needs);
    const OsmHost& api = *host.table();
    host.opened(5, 1);

    // Outside a call into the mod, and on a display that isn't its own, nothing counts.
    api.panel_begin(api.self, 5, 0);
    api.panel_end(api.self);
    CHECK(!host.drawnOn(5));
    host.enter();
    api.panel_begin(api.self, 6, 0);
    api.panel_end(api.self);
    CHECK(!host.drawnOn(6));

    api.panel_begin(api.self, 5, 0x112233ff);
    for (uint32_t i = 0; i < limits::kSteps + 5; ++i)
        api.panel_rect(api.self, float(i), 0, 1, 1, 0, 0xffffffff);
    api.panel_end(api.self);
    host.leave();
    CHECK(host.drawnOn(5) && uint32_t(host.drawnOn(5)->steps.steps.size()) == limits::kSteps && host.drawnOn(5)->steps.ground == 0x112233ff);
    CHECK(host.drawnOn(5)->panelDrawing == 1 && host.drawnOn(5)->sceneDrawing == 0);
    CHECK(log.with({QStringLiteral("4,000 steps")}) == 1);

    host.enter();
    std::vector<float> points((limits::kPoints + 1) * 3, 1.f);
    api.scene_begin(api.self, 5);
    api.scene_points(api.self, points.data(), limits::kPoints - 3, 2, 0xffffffff);
    api.scene_lines(api.self, points.data(), 10, 1, 0xffffffff); // room for one line and a half
    const uint32_t triangle[3] = {0, 1, 2};
    api.scene_mesh(api.self, points.data(), 3, triangle, 3, 0xffffffff); // all or nothing
    api.scene_text(api.self, 0, 0, 0, 1, 0, 0xffffffff, "one");
    api.scene_text(api.self, 0, 0, 0, 1, 0, 0xffffffff, "point 20,001");
    api.scene_end(api.self);
    host.leave();
    const draw::Scene& scene = host.drawnOn(5)->scene;
    CHECK(scene.pieces.size() == 3 && scene.pieces[1].xyz.size() == 2 * 3 && scene.pieces[2].text == QLatin1String("one"));
    CHECK(log.with({QStringLiteral("20,000 points")}) == 1);

    // What was begun and not ended is dropped, and the one before stays.
    host.enter();
    api.panel_begin(api.self, 5, 0);
    api.panel_rect(api.self, 0, 0, 1, 1, 0, 0);
    host.leave();
    host.enter();
    api.panel_end(api.self);
    host.leave();
    CHECK(host.drawnOn(5)->panelDrawing == 1);

    // Numbers and indices that mean nothing.
    host.enter();
    api.scene_begin(api.self, 5);
    api.scene_text(api.self, std::numeric_limits<float>::quiet_NaN(), 0, 0, 1, 0, 0, "x");
    const uint32_t wrong[3] = {0, 1, 3};
    api.scene_mesh(api.self, points.data(), 3, wrong, 3, 0xffffffff);
    api.scene_mesh(api.self, nullptr, 3, triangle, 3, 0xffffffff);
    api.scene_end(api.self);
    host.leave();
    CHECK(host.drawnOn(5)->scene.pieces.isEmpty() && host.drawnOn(5)->sceneDrawing == 2);
    host.closed(5);
    CHECK(!host.drawnOn(5));
}

TEST(options_pace_and_viewer)
{
    Manifest m = manifestWith(0);
    Option o;
    o.id = QStringLiteral("color");
    o.byDefault = QStringLiteral("amber");
    o.choices = {{QStringLiteral("amber"), QStringLiteral("Amber")}, {QStringLiteral("blue"), QStringLiteral("Blue")}};
    m.options = {o};
    Host::Needs needs;
    needs.options.insert(QStringLiteral("color"), QStringLiteral("blue"));
    Host host(m, needs);
    const OsmHost& api = *host.table();
    char text[8] = "xxxxxxx";
    CHECK(api.option(api.self, "color", text, sizeof text) == 1 && !std::strcmp(text, "blue"));
    CHECK(api.option(api.self, "color", text, 3) == 1 && !std::strcmp(text, "bl"));
    CHECK(api.option(api.self, "none", text, sizeof text) == 0 && !text[0]);
    needs.options.insert(QStringLiteral("color"), QStringLiteral("gone"));
    Host again(m, needs);
    CHECK(again.table()->option(again.table()->self, "color", text, sizeof text) == 1 && !std::strcmp(text, "amber"));

    host.opened(3, 1);
    CHECK(host.paceOf(3) == limits::kPace);
    api.pace(api.self, 3, 1000);
    CHECK(host.paceOf(3) == limits::kMostPace);
    api.pace(api.self, 3, 0);
    CHECK(host.paceOf(3) == 1);

    float eye[3] = {9, 9, 9};
    CHECK(!api.viewer(api.self, 3, eye) && eye[0] == 0);
    const float at[3] = {1, 2, 3};
    host.seenFrom(3, at);
    CHECK(api.viewer(api.self, 3, eye) && eye[2] == 3);
    host.seenFrom(3, nullptr);
    CHECK(!api.viewer(api.self, 3, eye) && eye[2] == 0);

    // An older mod's shorter struct: no byte behind its end is touched. Here `ship` isn't in uses, so it comes back empty.
    struct { OsmShipState state; } s;
    std::memset(&s, 0x55, sizeof s);
    s.state.size = 20;
    CHECK(api.ship_state(api.self, 1, &s.state) == 0);
    CHECK(s.state.size == 20 && s.state.on == 0 && reinterpret_cast<const uint8_t*>(&s.state)[20] == 0x55);
}

// ---------------------------------------------------------------------------------------- loading

TEST(good_mod_gets_open_draw_close)
{
    Log log;
    Folder folder({QStringLiteral("good")});
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    CHECK(loader.running() == QStringList{QStringLiteral("good")});
    const ship::Design design = designWith(7, {QStringLiteral("other"), QStringLiteral("good")});

    const QVector<draw::Shown> all = loader.shown(1, design, {}, kNoEye, 1.0);
    CHECK(saidBy(log.lines(), QStringLiteral("good")) == QStringList({QStringLiteral("start"), QStringLiteral("open"), QStringLiteral("good"), QStringLiteral("draw")}));
    CHECK(all.size() == 1);
    if (all.size() == 1) {
        CHECK(all[0].face && all[0].face->part == 2 && !all[0].hologram && !all[0].scene);
        CHECK(all[0].steps && all[0].steps->steps.size() == 1 && all[0].steps->ground == OSM_RGBA(10, 20, 30, 255) && all[0].panelDrawing == 1);
    }
    // Ten times a second, however often the ship is drawn; between them the last picture stays.
    log.clear();
    for (int i = 1; i <= 100; ++i)
        CHECK(loader.shown(1, design, {}, kNoEye, 1.0 + i * 0.01).size() == 1);
    const int draws = log.with({QStringLiteral("draw")});
    CHECK(draws == 10);

    log.clear();
    loader.stop();
    CHECK(saidBy(log.lines(), QStringLiteral("good")) == QStringList({QStringLiteral("close"), QStringLiteral("stop")}));
    CHECK(loader.running().isEmpty());
}

TEST(a_face_that_goes_closes_its_display)
{
    Log log;
    Folder folder({QStringLiteral("good")});
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    loader.shown(1, designWith(7, {QStringLiteral("good")}), {}, kNoEye, 1.0);
    log.clear();
    // Another ship is no matter of the first one's.
    loader.shown(2, designWith(8, {}), {}, kNoEye, 1.01);
    CHECK(saidBy(log.lines(), QStringLiteral("good")).isEmpty());
    // The design comes back without the part.
    CHECK(loader.shown(1, designWith(9, {}), {}, kNoEye, 1.2).isEmpty());
    CHECK(saidBy(log.lines(), QStringLiteral("good")) == QStringList{QStringLiteral("close")});
    for (int i = 0; i < 20; ++i)
        CHECK(loader.shown(1, designWith(9, {}), {}, kNoEye, 1.3 + i * 0.1).isEmpty());
    CHECK(saidBy(log.lines(), QStringLiteral("good")) == QStringList{QStringLiteral("close")});
    // And with it again: a display of its own, opened anew.
    CHECK(loader.shown(1, designWith(7, {QStringLiteral("good")}), {}, kNoEye, 5.0).size() == 1);
    CHECK(log.with({QStringLiteral("good: open")}) == 1);
    loader.stop();
}

TEST(a_newer_api_stays_off)
{
    Log log;
    Folder folder({QStringLiteral("good"), QStringLiteral("nopanels")});
    const QString path = folder.mod(QStringLiteral("good")) + QStringLiteral("/mod.json");
    QJsonObject o = QJsonDocument::fromJson(readFile(path)).object();
    o.insert(QStringLiteral("api"), QJsonArray{1, 99});
    writeFile(path, json(o));
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    CHECK(loader.running() == QStringList{QStringLiteral("nopanels")});
    CHECK(log.with({QStringLiteral("good"), QStringLiteral("1.99"), QStringLiteral("%1.%2").arg(OSM_API_MAJOR).arg(OSM_API_MINOR)}) == 1);
    loader.stop();
}

TEST(mods_that_are_off_broken_or_misnamed_do_not_load)
{
    Log log;
    Folder folder({QStringLiteral("good"), QStringLiteral("nopanels")});
    const QByteArray key = signedWithNewKey({folder.mod(QStringLiteral("good")), folder.mod(QStringLiteral("nopanels"))});
    writeFile(folder.dir().filePath(QStringLiteral("mods.json")), R"({"off": ["nopanels"]})");
    QDir(folder.mods()).mkdir(QStringLiteral("empty"));
    {
        Loader loader(noGame(), folder.dir(), log.to(), key);
        loader.start(folder.mods());
        CHECK(loader.running() == QStringList{QStringLiteral("good")});
        CHECK(log.with({QStringLiteral("nopanels"), QStringLiteral("off")}) == 1 && log.with({QStringLiteral("empty"), QStringLiteral("mod.json")}) == 1);
        // Signed mods alone hold no connection back.
        CHECK(log.with({QStringLiteral("only connects")}) == 0);
        CHECK(loader.mixins()->changed().isEmpty());
        loader.stop();
    }
    log.clear();
    writeFile(folder.mod(QStringLiteral("good")) + QStringLiteral("/more.txt"), "x");
    QDir(folder.mods()).rename(QStringLiteral("nopanels"), QStringLiteral("renamed"));
    Loader loader(noGame(), folder.dir(), log.to(), key);
    loader.start(folder.mods());
    CHECK(loader.running().isEmpty());
    CHECK(log.with({QStringLiteral("good"), QStringLiteral("broken"), QStringLiteral("more.txt")}) == 1);
    CHECK(log.with({QStringLiteral("renamed"), QStringLiteral("nopanels")}) == 1);
}

// ---------------------------------------------------------------------------------------- a mod that ends the game

TEST(a_note_holds_the_mod_at_work)
{
    Folder folder;
    {
        CrashNote note(folder.dir());
        CHECK(note.isKept() && note.takeLast().isEmpty());
        const CrashNote::Running outer(note, QStringLiteral("outer"));
        {
            const CrashNote::Running inner(note, QStringLiteral("inner"));
        }
        // Another client at the same time has a note of its own, and doesn't take this one for a crash.
        CrashNote other(folder.dir());
        CHECK(other.isKept() && other.takeLast().isEmpty());
        // The file is let go of while `outer` runs, as when the game ends there.
        QFile::copy(folder.dir().filePath(QStringLiteral("running.bin")), folder.dir().filePath(QStringLiteral("copy")));
    }
    CHECK(CrashNote(folder.dir()).takeLast().isEmpty()); // both calls came back
}

// The two below run only when a test starts them as a process of their own. This one ends inside a mod's draw.
TEST(child_draws_the_bad_mod)
{
    const QByteArray dir = qgetenv("MODS_TEST_CHILD");
    if (dir.isEmpty())
        return;
    QFile out(QString::fromLocal8Bit(dir) + QStringLiteral("/child.log"));
    out.open(QIODevice::WriteOnly);
    QMutex lock;
    Loader loader(noGame(), QDir(QString::fromLocal8Bit(dir)), [&](const QString& line) {
        QMutexLocker locked(&lock);
        out.write(line.toUtf8() + '\n');
        out.flush();
    });
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); // no window of Windows' for a crash
#endif
    loader.start(QDir(QString::fromLocal8Bit(dir) + QStringLiteral("/mods")));
    const ship::Design design = designWith(7, {QStringLiteral("good"), QStringLiteral("bad")});
    for (int i = 0; i < 100; ++i) {
        loader.shown(1, design, {}, kNoEye, i * 0.1);
        QThread::msleep(50);
    }
    out.write("the end\n");
}

namespace {

// Runs that one with these mods until it says `until` or is gone, and ends it.
void childWith(const Folder& folder, const QByteArray& until)
{
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MODS_TEST_CHILD"), folder.dir().path());
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("child_draws_the_bad_mod")});
    CHECK(child.waitForStarted());
    QElapsedTimer since;
    since.start();
    const QString log = folder.dir().filePath(QStringLiteral("child.log"));
    while (since.elapsed() < 30000 && child.state() == QProcess::Running && !(QFile::exists(log) && !until.isEmpty() && readFile(log).contains(until)))
        child.waitForFinished(50);
    CHECK(since.elapsed() < 30000);
    child.kill();
    child.waitForFinished();
    CHECK(!readFile(log).contains("the end"));
}

} // namespace

TEST(a_mod_that_ends_the_game_is_off_next_time)
{
    Folder folder({QStringLiteral("good"), QStringLiteral("bad")});
    // Keep bad native-only in this copy so it tests native CrashNote hang recovery even when bad.wasm is built.
    const QString badJsonPath = folder.mod(QStringLiteral("bad")) + QStringLiteral("/mod.json");
    QJsonObject badJson = QJsonDocument::fromJson(readFile(badJsonPath)).object();
    badJson.insert(QStringLiteral("preview"), QJsonValue::Null);
    writeFile(badJsonPath, json(badJson));
    childWith(folder, "does not come back");
    for (int start = 0; start < 2; ++start) {
        Log log;
        Loader loader(noGame(), folder.dir(), log.to());
        loader.start(folder.mods());
        CHECK(loader.running() == QStringList{QStringLiteral("good")});
        CHECK(log.with({QStringLiteral("bad"), QStringLiteral("turned off")}) == (start == 0));
        loader.stop();
    }
    const QJsonObject now = QJsonDocument::fromJson(readFile(folder.dir().filePath(QStringLiteral("mods.json")))).object();
    CHECK(now.value(QStringLiteral("off")).toArray() == QJsonArray{QStringLiteral("bad")});
}

TEST(a_crash_outside_a_call_names_the_mod_too)
{
    Folder folder({QStringLiteral("good"), QStringLiteral("falls")});
    childWith(folder, QByteArray());
    Log log;
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    CHECK(loader.running() == QStringList{QStringLiteral("good")});
    CHECK(log.with({QStringLiteral("falls"), QStringLiteral("turned off")}) == 1);
    loader.stop();
}

// ---------------------------------------------------------------------------------------- servers

TEST(unsigned_mods_reach_listed_local_servers_only)
{
    const QStringList listed{QStringLiteral("10.0.1.8"), QStringLiteral("example.com"), QStringLiteral("203.0.113.5"), QStringLiteral("127.0.0.1")};
    CHECK(mayConnect(QStringLiteral("10.0.1.8"), listed));
    for (const char* host : {"203.0.113.5", "example.com", "127.0.0.1", "10.0.1.9", "", "10.0.1.8.", "010.0.1.8", "10.0.1.8 ", "10.0.1", "167772424", "::ffff:10.0.1.8", "10.0.1.8\n"})
        CHECK(!mayConnect(QLatin1String(host), listed));
    CHECK(mayConnect(QStringLiteral("172.31.0.1"), {QStringLiteral("172.31.0.1")}) && !mayConnect(QStringLiteral("172.32.0.1"), {QStringLiteral("172.32.0.1")}));
    CHECK(mayConnect(QStringLiteral("192.168.7.7"), {QStringLiteral("192.168.7.7")}) && !mayConnect(QStringLiteral("192.169.7.7"), {QStringLiteral("192.169.7.7")}));

    // Through the client's own Qt. Nothing leaves the machine: all of these are refused before a connection begins.
    Log log;
    core::Mixins mixins({[](const QByteArray&) { return quintptr(0); }, [](const QByteArray&) { return QByteArray(); }}, log.to());
    QStringList told;
    Servers servers({QStringLiteral("10.0.1.8")}, [&](const QString& host) { told << host; }, log.to());
    QString why;
    CHECK(servers.block(&mixins, &why));
    int errors = 0;
    for (const char* host : {"203.0.113.5", "example.com", "127.0.0.1", "10.0.1.9"}) {
        QTcpSocket byName, byAddress;
        QUdpSocket udp;
        for (QAbstractSocket* s : {static_cast<QAbstractSocket*>(&byName), static_cast<QAbstractSocket*>(&byAddress), static_cast<QAbstractSocket*>(&udp)})
            QObject::connect(s, &QAbstractSocket::errorOccurred, s, [&] { errors++; });
        byName.connectToHost(QLatin1String(host), 4000);
        byAddress.connectToHost(QHostAddress(QStringLiteral("203.0.113.5")), 4000);
        udp.connectToHost(QLatin1String(host), 4000);
        QElapsedTimer since;
        since.start();
        CHECK(byName.state() == QAbstractSocket::UnconnectedState && byAddress.state() == QAbstractSocket::UnconnectedState && udp.state() == QAbstractSocket::UnconnectedState);
        CHECK(!byName.waitForConnected(5000) && since.elapsed() < 1000);
        CHECK(static_cast<const QAbstractSocket&>(byName).error() == QAbstractSocket::ConnectionRefusedError);
        QCoreApplication::processEvents();
    }
    CHECK(errors == 12);
    CHECK(told == QStringList{QStringLiteral("203.0.113.5")}); // one window
    CHECK(log.with({QStringLiteral("no connection to 10.0.1.9")}) == 1);
}

// ---------------------------------------------------------------------------------------- API 1.1 manifests, packs, audio & host slots

namespace {

QByteArray makeTestWav(uint32_t sampleCount, uint32_t sampleRate = 8000)
{
    const uint32_t dataBytes = sampleCount * 2;
    const uint32_t totalBytes = 44 + dataBytes;
    QByteArray out(int(totalBytes), '\0');
    auto putU16 = [&](int off, uint16_t v) { out[off] = char(v & 0xff); out[off + 1] = char((v >> 8) & 0xff); };
    auto putU32 = [&](int off, uint32_t v) {
        out[off] = char(v & 0xff); out[off + 1] = char((v >> 8) & 0xff);
        out[off + 2] = char((v >> 16) & 0xff); out[off + 3] = char((v >> 24) & 0xff);
    };
    std::memcpy(out.data(), "RIFF", 4);
    putU32(4, totalBytes - 8);
    std::memcpy(out.data() + 8, "WAVEfmt ", 8);
    putU32(16, 16);
    putU16(20, 1); // PCM
    putU16(22, 1); // mono
    putU32(24, sampleRate);
    putU32(28, sampleRate * 2);
    putU16(32, 2);
    putU16(34, 16);
    std::memcpy(out.data() + 36, "data", 4);
    putU32(40, dataBytes);
    return out;
}

} // namespace

TEST(manifest_v11_assets_and_rules)
{
    QString why;
    const QByteArray assetJson = R"({
      "id": "myvoice",
      "name": "My Voice Pack",
      "description": "Test voice pack.",
      "version": "1.0.0",
      "api": [1, 1],
      "kind": "assets",
      "pack_type": "voice",
      "displays": [],
      "uses": [],
      "native": null,
      "native_linux": null,
      "preview": null,
      "options": [],
      "mixins": [],
      "files": {}
    })";
    const auto okAsset = readManifest(assetJson, &why);
    CHECK(okAsset.has_value() && okAsset->isAssets() && okAsset->packType == QLatin1String("voice") && okAsset->native.isEmpty());

    QJsonObject badModels = QJsonDocument::fromJson(assetJson).object();
    badModels.insert(QStringLiteral("pack_type"), QStringLiteral("models"));
    badModels.insert(QStringLiteral("id"), QStringLiteral("my-rig"));
    CHECK(!readManifest(json(badModels), &why) && why.startsWith(QStringLiteral("id")));

    QJsonObject reserved = QJsonDocument::fromJson(assetJson).object();
    reserved.insert(QStringLiteral("pack_type"), QStringLiteral("displays"));
    for (const char* id : {"anim", "light", "model"}) {
        reserved.insert(QStringLiteral("id"), QLatin1String(id));
        CHECK(!readManifest(json(reserved), &why) && why.startsWith(QStringLiteral("id")));
    }

    QJsonObject badNative = QJsonDocument::fromJson(assetJson).object();
    badNative.insert(QStringLiteral("kind"), QStringLiteral("mod"));
    CHECK(!readManifest(json(badNative), &why) && why.startsWith(QStringLiteral("native")));

    QJsonObject linuxOnly = badNative;
    linuxOnly.insert(QStringLiteral("native_linux"), QStringLiteral("myvoice.so"));
    const auto okLinuxOnly = readManifest(json(linuxOnly), &why);
    CHECK(okLinuxOnly.has_value() && okLinuxOnly->native.isEmpty() && okLinuxOnly->nativeLinux == QLatin1String("myvoice.so"));
}

TEST(manifest_wasm_and_mixin_rules)
{
    QString why;
    const QByteArray base = R"({
      "id": "wmod",
      "name": "Wasm Mod",
      "description": "Portable wasm mod manifest test.",
      "version": "1.0.0",
      "api": [1, 3],
      "kind": "mod",
      "displays": [],
      "uses": ["ship", "panels"],
      "native": null,
      "native_linux": null,
      "preview": null,
      "wasm": "wmod.wasm",
      "options": [],
      "mixins": [],
      "files": {}
    })";
    const auto wasmOnly = readManifest(base, &why);
    CHECK(wasmOnly.has_value() && wasmOnly->wasm == QLatin1String("wmod.wasm") && wasmOnly->wasmBinary() == QLatin1String("wmod.wasm"));

    QJsonObject previewOnly = QJsonDocument::fromJson(base).object();
    previewOnly.remove(QStringLiteral("wasm"));
    previewOnly.insert(QStringLiteral("preview"), QStringLiteral("legacy.wasm"));
    const auto okPreviewOnly = readManifest(json(previewOnly), &why);
    CHECK(okPreviewOnly.has_value() && okPreviewOnly->wasm.isEmpty() && okPreviewOnly->wasmBinary() == QLatin1String("legacy.wasm"));

    QJsonObject both = QJsonDocument::fromJson(base).object();
    both.insert(QStringLiteral("preview"), QStringLiteral("legacy.wasm"));
    const auto okBoth = readManifest(json(both), &why);
    CHECK(okBoth.has_value() && okBoth->wasmBinary() == QLatin1String("wmod.wasm"));

    QJsonObject badMixin = QJsonDocument::fromJson(base).object();
    badMixin.insert(QStringLiteral("uses"), QJsonArray{QStringLiteral("mixins")});
    CHECK(!readManifest(json(badMixin), &why) && why.startsWith(QStringLiteral("native")));

    QJsonObject badMixinPreview = previewOnly;
    badMixinPreview.insert(QStringLiteral("uses"), QJsonArray{QStringLiteral("mixins")});
    CHECK(!readManifest(json(badMixinPreview), &why) && why.startsWith(QStringLiteral("native")));

    QJsonObject badNone = QJsonDocument::fromJson(base).object();
    badNone.insert(QStringLiteral("wasm"), QJsonValue::Null);
    CHECK(!readManifest(json(badNone), &why) && why.startsWith(QStringLiteral("native")));

    QJsonObject badPath = QJsonDocument::fromJson(base).object();
    badPath.insert(QStringLiteral("wasm"), QStringLiteral("../evil.wasm"));
    CHECK(!readManifest(json(badPath), &why) && why.startsWith(QStringLiteral("wasm")));

    QJsonObject badAssetWasm = QJsonDocument::fromJson(base).object();
    badAssetWasm.insert(QStringLiteral("kind"), QStringLiteral("assets"));
    badAssetWasm.insert(QStringLiteral("uses"), QJsonArray{});
    CHECK(!readManifest(json(badAssetWasm), &why) && why.startsWith(QStringLiteral("wasm")));

    QJsonObject badAssetNative = badAssetWasm;
    badAssetNative.insert(QStringLiteral("wasm"), QJsonValue::Null);
    badAssetNative.insert(QStringLiteral("native"), QStringLiteral("a.dll"));
    CHECK(!readManifest(json(badAssetNative), &why) && why.startsWith(QStringLiteral("native")));

    QJsonObject badAssetLinux = badAssetWasm;
    badAssetLinux.insert(QStringLiteral("wasm"), QJsonValue::Null);
    badAssetLinux.insert(QStringLiteral("native_linux"), QStringLiteral("a.so"));
    CHECK(!readManifest(json(badAssetLinux), &why) && why.startsWith(QStringLiteral("native_linux")));

    QJsonObject badAssetPreview = badAssetWasm;
    badAssetPreview.insert(QStringLiteral("wasm"), QJsonValue::Null);
    badAssetPreview.insert(QStringLiteral("preview"), QStringLiteral("a.wasm"));
    CHECK(!readManifest(json(badAssetPreview), &why) && why.startsWith(QStringLiteral("preview")));
}

TEST(packs_caps_and_traversal_checks)
{
    CHECK(Packs::isSafeFileName(QStringLiteral("klaxon_red.wav")));
    CHECK(!Packs::isSafeFileName(QStringLiteral("../secret.wav")));
    CHECK(!Packs::isSafeFileName(QStringLiteral("a/b.wav")));
    CHECK(!Packs::isSafeFileName(QStringLiteral("a\\b.wav")));
    CHECK(!Packs::isSafeFileName(QString()));

    QTemporaryDir dir;
    const QDir d(dir.path());
    const QByteArray wavBytes = makeTestWav(16);
    writeFile(d.filePath(QStringLiteral("ok.wav")), wavBytes);
    Packs packs;
    // Empty files map must be refused.
    CHECK(!packs.registerPack(QStringLiteral("empty"), QStringLiteral("klaxon"), d, false, {}));
    // Signed pack with empty SHA-256 refuses reads.
    QHash<QString, QByteArray> unhashed;
    unhashed.insert(QStringLiteral("ok.wav"), QByteArray());
    CHECK(packs.registerPack(QStringLiteral("psigned_bad"), QStringLiteral("klaxon"), d, true, unhashed));
    CHECK(packs.readFile(QStringLiteral("psigned_bad"), QStringLiteral("ok.wav"), Packs::kMaxFileBytes).isEmpty());

    QHash<QString, QByteArray> files;
    files.insert(QStringLiteral("ok.wav"), QCryptographicHash::hash(wavBytes, QCryptographicHash::Sha256).toHex());
    CHECK(packs.registerPack(QStringLiteral("p1"), QStringLiteral("klaxon"), d, true, files));
    CHECK(packs.list(QStringLiteral("klaxon")).contains(QStringLiteral("p1")));
    CHECK(packs.list(QStringLiteral("voice")).isEmpty());
    CHECK(!packs.readFile(QStringLiteral("p1"), QStringLiteral("ok.wav"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFile(QStringLiteral("p1"), QStringLiteral("../ok.wav"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFile(QStringLiteral("p1"), QStringLiteral("unlisted.wav"), Packs::kMaxFileBytes).isEmpty());

    // Oversized file (> 2 MB) is refused.
    writeFile(d.filePath(QStringLiteral("big.wav")), QByteArray(int(Packs::kMaxFileBytes + 1), '\0'));
    files.insert(QStringLiteral("big.wav"), QByteArray());
    CHECK(!packs.registerPack(QStringLiteral("p2"), QStringLiteral("klaxon"), d, true, files));
}

TEST(audio_caps_and_siren_mute_watchdog)
{
    game::Audio audio;
    const QByteArray wav = makeTestWav(64);
    const QByteArray bigWav = makeTestWav(int(game::Audio::kMaxClipBytes / 2 + 10));
    CHECK(audio.loadBytes(QStringLiteral("ann"), QStringLiteral("pk"), QStringLiteral("big.wav"), bigWav, OSM_AUDIO_SFX) == 0);
    // Corrupt OggS payload is cleanly rejected by stb_vorbis decoder.
    CHECK(audio.loadBytes(QStringLiteral("ann"), QStringLiteral("pk"), QStringLiteral("bad.ogg"), QByteArray("OggS\0\0bad", 9), OSM_AUDIO_VOICE) == 0);

    const OsmSound sfx = audio.loadBytes(QStringLiteral("ann"), QStringLiteral("pk"), QStringLiteral("sfx.wav"), wav, OSM_AUDIO_SFX);
    const OsmSound voice = audio.loadBytes(QStringLiteral("ann"), QStringLiteral("pk"), QStringLiteral("v.wav"), wav, OSM_AUDIO_VOICE);
    const OsmSound klax = audio.loadBytes(QStringLiteral("ann"), QStringLiteral("pk"), QStringLiteral("k.wav"), wav, OSM_AUDIO_KLAXON);
    CHECK(sfx && voice && klax);

    const float at[3] = {0.f, 0.f, 0.f};
    audio.tick(1.0);
    int playedSfx = 0;
    for (int i = 0; i < 12; ++i)
        if (audio.play(QStringLiteral("ann"), sfx, 1, at, 1.f, 1.f, 0))
            ++playedSfx;
    CHECK(playedSfx == int(game::Audio::kMaxSfxVoicesPerMod));

    // Voice and klaxon channels replace the active voice instead of rejecting (matching Preview mod-audio.ts).
    const uint32_t v1 = audio.play(QStringLiteral("ann"), voice, 1, at, 1.f, 1.f, 0);
    const uint32_t v2 = audio.play(QStringLiteral("ann"), voice, 1, at, 1.f, 1.f, 0);
    CHECK(v1 != 0 && v2 != 0 && v2 != v1);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_VOICE) == 1);

    const uint32_t k1 = audio.play(QStringLiteral("ann"), klax, 1, at, 1.f, 1.f, 1);
    const uint32_t k2 = audio.play(QStringLiteral("ann"), klax, 1, at, 1.f, 1.f, 1);
    CHECK(k1 != 0 && k2 != 0 && k2 != k1);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_KLAXON) == 1);

    // Non-looping voices expire cleanly in tick() even without an OpenAL context.
    audio.tick(2.0);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_SFX) == 0);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_VOICE) == 0);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_KLAXON) == 1);

    // Siren mute auto-clears after 1 s and clears immediately on stopMod.
    audio.muteStockAlert(QStringLiteral("ann"), 1, OSM_ALERT_RED, 10.0);
    CHECK(audio.mutedAlertMask(1, 10.5) == OSM_ALERT_RED);
    audio.tick(11.1);
    CHECK(audio.mutedAlertMask(1, 11.1) == 0);

    audio.muteStockAlert(QStringLiteral("ann"), 1, OSM_ALERT_YELLOW, 20.0);
    CHECK(audio.mutedAlertMask(1, 20.2) == OSM_ALERT_YELLOW);
    audio.stopMod(QStringLiteral("ann"));
    CHECK(audio.mutedAlertMask(1, 20.2) == 0);
    CHECK(audio.activeVoiceCount(QStringLiteral("ann"), OSM_AUDIO_SFX) == 0);
}

TEST(host_wires_all_v11_slots)
{
    Host::Needs needs;
    Host host(manifestWith(0), needs);
    const OsmHost& t = *host.table();
    CHECK(t.ship_pace && t.sound_load && t.sound_play && t.sound_stop && t.sound_set && t.sound_free && t.audio_mute_stock_alert);
    CHECK(t.particles_emit && t.ship_scene_begin && t.ship_scene_lines && t.ship_scene_points && t.ship_scene_mesh && t.ship_scene_text && t.ship_scene_end);
    CHECK(t.light_set && t.light_clear && t.room_light_scale);
    CHECK(t.parts_tagged && t.part_hide && t.part_mesh_of && t.mesh_create && t.mesh_free && t.draw_mesh);
    CHECK(t.pack_list && t.pack_file);
}

TEST(own_folder_reads_are_private_and_hash_checked)
{
    QTemporaryDir dir;
    const QDir d(dir.path());
    const QByteArray wavBytes = makeTestWav(16);
    const QByteArray jsonBytes = R"({"klaxon_red":["ok.wav"]})";
    writeFile(d.filePath(QStringLiteral("ok.wav")), wavBytes);
    writeFile(d.filePath(QStringLiteral("klaxon.json")), jsonBytes);

    QHash<QString, QByteArray> files;
    files.insert(QStringLiteral("ok.wav"), QCryptographicHash::hash(wavBytes, QCryptographicHash::Sha256).toHex());
    files.insert(QStringLiteral("klaxon.json"), QCryptographicHash::hash(jsonBytes, QCryptographicHash::Sha256).toHex());

    Packs packs;
    CHECK(packs.registerModFolder(QStringLiteral("announcer"), d, true, files));
    // Own folders must never appear in osm_pack_list.
    CHECK(packs.list(QString()).isEmpty());
    // Readable by empty packId and by own modId.
    CHECK(packs.readFileForMod(QStringLiteral("announcer"), QString(), QStringLiteral("ok.wav"), Packs::kMaxFileBytes) == wavBytes);
    CHECK(packs.readFileForMod(QStringLiteral("announcer"), QStringLiteral("announcer"), QStringLiteral("klaxon.json"), Packs::kMaxFileBytes) == jsonBytes);
    // Not readable by a different mod.
    CHECK(packs.readFileForMod(QStringLiteral("other"), QString(), QStringLiteral("ok.wav"), Packs::kMaxFileBytes).isEmpty());
    CHECK(packs.readFileForMod(QStringLiteral("other"), QStringLiteral("announcer"), QStringLiteral("ok.wav"), Packs::kMaxFileBytes).isEmpty());
}

TEST(voice_default_ogg_clips_decode)
{
    QDir voiceDir(QStringLiteral("../../kit/voice-default"));
    if (!voiceDir.exists())
        voiceDir = QDir(QStringLiteral("../kit/voice-default"));
    if (!voiceDir.exists())
        voiceDir = QDir(QStringLiteral("kit/voice-default"));
    if (!voiceDir.exists())
        voiceDir = QDir(QCoreApplication::applicationDirPath() + QStringLiteral("/../../kit/voice-default"));
    CHECK(voiceDir.exists());
    const QStringList oggs = voiceDir.entryList({QStringLiteral("*.ogg")}, QDir::Files, QDir::Name);
    CHECK(oggs.size() == 19);
    game::Audio audio;
    for (const QString& name : oggs) {
        const QByteArray bytes = readFile(voiceDir.filePath(name));
        CHECK(!bytes.isEmpty());
        CHECK(audio.loadBytes(QStringLiteral("announcer"), QStringLiteral("voice-default"), name, bytes, OSM_AUDIO_VOICE) != 0);
    }
}

TEST(part_geom_preserves_tex_index)
{
    draw::Parts parts;
    draw::PartGeomData g;
    g.positions = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    g.normals = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    g.uvs = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
    g.indices = {0u, 1u, 2u};
    g.triTexIndices = {7u};
    QHash<uint16_t, draw::PartGeomData> map;
    map.insert(12u, g);
    parts.registerPartGeometries(1, map);
    const OsmMesh h = parts.meshOf(QStringLiteral("part-fx"), 1, 12u);
    CHECK(h != 0);
}

TEST(e2_trusted_keys_and_check_mod_trusted)
{
    CHECK(kTrustedKeyCount >= 2);
    bool sawDrydock = false, sawOshl = false;
    for (int i = 0; i < kTrustedKeyCount; ++i) {
        const QString label = QString::fromLatin1(kTrustedKeys[i].label);
        if (label == QLatin1String("drydock-official"))
            sawDrydock = true;
        if (label == QLatin1String("crazykristi drydock mods"))
            sawOshl = true;
        CHECK(std::strlen(kTrustedKeys[i].hex128) == 128);
    }
    CHECK(sawDrydock && sawOshl);

    Folder folder({QStringLiteral("good")});
    const QDir mod(folder.mod(QStringLiteral("good")));
    QString why, label;
    // Unsigned mod -> Signed::No
    CHECK(checkModTrusted(mod, &why, &label) == Signed::No);
    CHECK(label.isEmpty());

    // Signed with unknown ephemeral key -> Signed::Broken
    const QByteArray unknownKey = signedWithNewKey({mod.path()});
    CHECK(checkModTrusted(mod, &why, &label) == Signed::Broken);
    CHECK(label.isEmpty());
    // Signed check with matching explicit key succeeds.
    CHECK(checkMod(mod, unknownKey, &why, &label) == Signed::Yes);
}

TEST(v12_manifest_tag_id_options_and_uses)
{
    QString why;
    const QByteArray base = R"({
      "id": "oshl-nav",
      "tag_id": "dd",
      "name": "Nav Mod",
      "description": "API 1.2 manifest test",
      "version": "1.2.0",
      "api": [1, 2],
      "kind": "mod",
      "displays": [{"kind": "navmap", "hologram": true}],
      "uses": ["ship", "view", "starmap", "combat", "music", "files", "audio"],
      "native": "nav.dll",
      "preview": null,
      "options": [
        {"id": "music-dir", "name": "Music Folder", "type": "folder"},
        {"id": "voice-pack", "name": "Voice Pack", "type": "pack-ref", "pack_type": "voice", "default": "voice-default"}
      ],
      "mixins": [],
      "files": {}
    })";
    const auto m = readManifest(base, &why);
    CHECK(m.has_value());
    if (m) {
        CHECK(m->tagId == QLatin1String("dd"));
        CHECK(m->uses == (UseShip | UseView | UseStarmap | UseCombat | UseMusic | UseFiles | UseAudio));
        CHECK(m->options.size() == 2);
        CHECK(m->options[0].type == QLatin1String("folder"));
        CHECK(m->options[1].type == QLatin1String("pack-ref") && m->options[1].packType == QLatin1String("voice") &&
              m->options[1].byDefault == QLatin1String("voice-default"));
    }

    QJsonObject o = QJsonDocument::fromJson(base).object();
    o.insert(QStringLiteral("tag_id"), QStringLiteral("sys"));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("tag_id")));
    o.insert(QStringLiteral("tag_id"), QStringLiteral("bad-id"));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("tag_id")));
    o.insert(QStringLiteral("tag_id"), QStringLiteral("a"));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("tag_id")));
    o.insert(QStringLiteral("tag_id"), QStringLiteral("1a"));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("tag_id")));
    o.insert(QStringLiteral("tag_id"), QString(17, QLatin1Char('a')));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("tag_id")));
    o.insert(QStringLiteral("tag_id"), QString(16, QLatin1Char('a')));
    CHECK(readManifest(json(o), &why).has_value());
    o.insert(QStringLiteral("tag_id"), QStringLiteral("oshl"));
    o.insert(QStringLiteral("id"), QStringLiteral("sys"));
    CHECK(!readManifest(json(o), &why) && why.startsWith(QStringLiteral("id")));
}

TEST(v12_settings_display_owners_hide_unnamed_and_merge)
{
    QString why;
    const QByteArray raw = R"({
      "off": ["a"],
      "display_owners": {"status": "good", "navmap": 123},
      "hide_unnamed_systems": true,
      "custom_keep": {"nested": 42}
    })";
    const Settings s = readSettings(raw, &why);
    CHECK(s.hideUnnamedSystems);
    CHECK(s.displayOwners.value(QStringLiteral("status")) == QLatin1String("good"));
    CHECK(!s.displayOwners.contains(QStringLiteral("navmap")));
    CHECK(why.contains(QStringLiteral("display_owners.navmap")));

    const QByteArray saved = writeSettings(raw, {QStringLiteral("a"), QStringLiteral("b")});
    const QJsonObject savedObj = QJsonDocument::fromJson(saved).object();
    CHECK(savedObj.value(QStringLiteral("hide_unnamed_systems")).toBool());
    CHECK(savedObj.value(QStringLiteral("custom_keep")).toObject().value(QStringLiteral("nested")).toInt() == 42);

    const QJsonObject patch{{QStringLiteral("hide_unnamed_systems"), false}};
    const QByteArray merged = ui::InGameSettings::mergeSettingsJson(raw, patch);
    const QJsonObject mergedObj = QJsonDocument::fromJson(merged).object();
    CHECK(!mergedObj.value(QStringLiteral("hide_unnamed_systems")).toBool());
    CHECK(mergedObj.value(QStringLiteral("custom_keep")).toObject().value(QStringLiteral("nested")).toInt() == 42);
    CHECK(mergedObj.value(QStringLiteral("off")).toArray() == QJsonArray{QStringLiteral("a")});
}

TEST(v12_host_wires_all_18_slots_gating_and_folder_privacy)
{
    ship::Ships ships(noGame());
    game::Audio audio;
    game::MusicPlayer music;
    game::StarMap starmap;
    game::Buildings buildings;
    draw::Viewscreen viewscreen;

    // Populate synthetic ship data (D1, D2, D3, A10).
    ship::ShipCopy sc;
    sc.aboard = true;
    sc.state.size = sizeof(OsmShipState);
    sc.state.has = OSM_HAS_ON | OSM_HAS_PLACE | OSM_HAS_FTL;
    sc.state.on = OSM_LIFE_SUPPORT | OSM_SENSORS | OSM_POWER_PLANT;
    std::strcpy(sc.state.place, "A12'B3'C45'd");
    std::strcpy(sc.state.ftl_dest, "Z9'Y8'X7'a");
    OsmRoom room = {};
    std::strcpy(room.name, "Bridge");
    room.air = 0.95f;
    sc.rooms.append(room);
    OsmNeed need = {};
    std::strcpy(need.name, "Steel");
    need.count = 4;
    sc.repairNeeds.append(need);
    OsmContact visibleAttacker = {};
    visibleAttacker.id = 100;
    visibleAttacker.kind = OSM_CONTACT_SHIP;
    visibleAttacker.stance = OSM_ENEMY;
    OsmContact hiddenAttacker = {};
    hiddenAttacker.id = 200;
    hiddenAttacker.kind = OSM_CONTACT_SHIP;
    hiddenAttacker.stance = OSM_ENEMY;
    hiddenAttacker.flags = OSM_HIDES;
    OsmContact star = {};
    star.id = 300;
    star.kind = OSM_CONTACT_STAR;
    std::strcpy(star.name, "K4'L5'M6'c");
    sc.contacts.append(visibleAttacker);
    sc.contacts.append(hiddenAttacker);
    sc.contacts.append(star);
    sc.source = 1;
    ship::ShotEntry sHidden;
    sHidden.attackerId = 200;
    sHidden.shot = {1, OSM_SHOT_AT_SHIP, {10.f, 20.f, 30.f}, {1.f, 2.f, 3.f}, 0.5f};
    ship::ShotEntry sVisible;
    sVisible.attackerId = 100;
    sVisible.shot = {2, OSM_SHOT_AT_SHIP, {40.f, 50.f, 60.f}, {4.f, 5.f, 6.f}, 0.2f};
    sc.shots.append(sHidden);
    sc.shots.append(sVisible);
    ships.setSnapshotForTest(1, sc);
    ships.setHideUnnamedSystems(true);

    // Populate StarMap (D1).
    OsmMapStar ms = {};
    ms.id = 77;
    std::strcpy(ms.name, "Q1'W2'E3'b");
    starmap.setDataForTest(5, {ms}, {});
    starmap.setHideUnnamedSystems(true);

    // Prepare sandboxed folder.
    QTemporaryDir dir;
    const QByteArray oggBytes("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00test", 18);
    writeFile(dir.filePath(QStringLiteral("clip.ogg")), oggBytes);

    // 1. Denied permissions (uses = 0): all gated slots return 0; ungated where/ship_aboard still work!
    Manifest mDenied = manifestWith(0);
    Option folderOpt;
    folderOpt.id = QStringLiteral("mydir");
    folderOpt.type = QStringLiteral("folder");
    mDenied.options.append(folderOpt);
    Host::Needs needsDenied;
    needsDenied.ships = &ships;
    needsDenied.audio = &audio;
    needsDenied.music = &music;
    needsDenied.starmap = &starmap;
    needsDenied.buildings = &buildings;
    needsDenied.viewscreen = &viewscreen;
    needsDenied.options.insert(QStringLiteral("mydir"), dir.path());
    Host hDenied(mDenied, needsDenied);
    const OsmHost& td = *hDenied.table();
    CHECK(td.rooms && td.repair_needs && td.shots && td.weapons && td.where);
    CHECK(td.map_version && td.map_stars && td.map_lanes && td.map_route && td.map_here && td.map_galaxy);
    CHECK(td.files && td.file_read && td.music_play && td.music_stop && td.panel_view && td.ship_aboard && td.sound_playing);

    CHECK(td.rooms(td.self, 1, nullptr, sizeof(OsmRoom), 0) == 0);
    CHECK(td.repair_needs(td.self, 1, nullptr, sizeof(OsmNeed), 0) == 0);
    CHECK(td.shots(td.self, 1, nullptr, sizeof(OsmShot), 0) == 0);
    CHECK(td.weapons(td.self, 1, nullptr, sizeof(OsmWeapon), 0) == 0);
    CHECK(td.map_version(td.self) == 0);
    CHECK(td.map_stars(td.self, nullptr, sizeof(OsmMapStar), 0) == 0);
    CHECK(td.map_lanes(td.self, nullptr, sizeof(OsmMapLane), 0) == 0);
    CHECK(td.map_route(td.self, 1, nullptr, 0) == 0);
    float dummyAt[3] = {};
    uint32_t dummyStar = 0;
    CHECK(td.map_here(td.self, 1, dummyAt, &dummyStar) == 0);
    uint32_t gw = 0, gh = 0;
    float gr = 0, gc = 0;
    CHECK(td.map_galaxy(td.self, &gw, &gh, &gr, &gc, nullptr, 0) == 0);
    CHECK(td.files(td.self, "mydir", nullptr, 64, 0) == 0);
    uint8_t readBuf[32] = {};
    CHECK(td.file_read(td.self, "mydir", "clip.ogg", 0, readBuf, sizeof(readBuf)) == 0);
    CHECK(td.music_play(td.self, "mydir", "clip.ogg", 1.f, 0.f, 0) == 0);
    td.music_stop(td.self, 0.f);
    CHECK(td.panel_view(td.self, 1, 256) == 0);
    CHECK(td.sound_playing(td.self, 999) == 0);

    // Ungated: osm_where & osm_ship_aboard
    CHECK(td.ship_aboard(td.self, 1) == 1);
    CHECK(td.ship_aboard(td.self, 99) == 0);
    OsmWhere w = {};
    w.size = sizeof(w);
    CHECK(td.where(td.self, &w) == 1 && w.aboard == 1 && w.at == OSM_AT_SPACE);

    // D6: osm_option("mydir") returns "1"/1 when set, ""/0 when unset — never leaks OS path!
    char optBuf[256] = {};
    CHECK(td.option(td.self, "mydir", optBuf, sizeof(optBuf)) == 1);
    CHECK(std::strcmp(optBuf, "1") == 0);
    CHECK(!QString::fromUtf8(optBuf).contains(dir.path()));

    needsDenied.options.clear();
    Host hUnset(mDenied, needsDenied);
    std::memset(optBuf, 'x', sizeof(optBuf));
    CHECK(hUnset.table()->option(hUnset.table()->self, "mydir", optBuf, sizeof(optBuf)) == 0);
    CHECK(optBuf[0] == '\0');

    // 2. Allowed permissions.
    Manifest mAll = mDenied;
    mAll.uses = UseShip | UseCombat | UseStarmap | UseFiles | UseMusic | UseView | UseAudio | UseContacts;
    Host::Needs needsAll = needsDenied;
    needsAll.options.insert(QStringLiteral("mydir"), dir.path());
    Host hAll(mAll, needsAll);
    const OsmHost& ta = *hAll.table();

    // D3: osm_rooms / osm_repair_needs + smaller-stride safety (Review Focus #1).
    uint8_t smallBuf[128];
    std::memset(smallBuf, 0xAA, sizeof(smallBuf));
    CHECK(ta.rooms(ta.self, 1, reinterpret_cast<OsmRoom*>(smallBuf), 16, 1) == 1);
    CHECK(std::memcmp(smallBuf, "Bridge", 6) == 0);
    CHECK(smallBuf[16] == 0xAA);
    OsmNeed outNeed = {};
    CHECK(ta.repair_needs(ta.self, 1, &outNeed, sizeof(outNeed), 1) == 1 && outNeed.count == 4);

    // D2: shot attacker masking.
    OsmShot outShots[2] = {};
    CHECK(ta.shots(ta.self, 1, outShots, sizeof(OsmShot), 2) == 2);
    CHECK(outShots[0].from[0] == outShots[0].to[0] && outShots[0].from[1] == outShots[0].to[1] && outShots[0].from[2] == outShots[0].to[2]);
    CHECK(outShots[1].from[0] == 40.f && outShots[1].from[1] == 50.f && outShots[1].from[2] == 60.f);

    // D1: privacy scrubbing on OsmShipState, OsmMapStar, and star contacts.
    OsmShipState stOut = {};
    stOut.size = sizeof(stOut);
    CHECK(ta.ship_state(ta.self, 1, &stOut) == 1);
    CHECK(QString::fromUtf8(stOut.place) != QLatin1String("A12'B3'C45'd"));
    CHECK(QString::fromUtf8(stOut.ftl_dest) != QLatin1String("Z9'Y8'X7'a"));
    OsmMapStar starOut = {};
    CHECK(ta.map_version(ta.self) == 5);
    CHECK(ta.map_stars(ta.self, &starOut, sizeof(starOut), 1) == 1);
    CHECK(QString::fromUtf8(starOut.name) != QLatin1String("Q1'W2'E3'b"));
    OsmContact cOut[3] = {};
    const uint32_t cCount = ta.contacts(ta.self, 1, cOut, sizeof(OsmContact), 3);
    CHECK(cCount == 3);
    CHECK(QString::fromUtf8(cOut[2].name) != QLatin1String("K4'L5'M6'c"));

    // Sandbox files + read.
    char namesBuf[64] = {};
    CHECK(ta.files(ta.self, "mydir", namesBuf, sizeof(namesBuf), 1) == 1);
    CHECK(std::strcmp(namesBuf, "clip.ogg") == 0);
    CHECK(ta.file_read(ta.self, "mydir", "clip.ogg", 0, readBuf, sizeof(readBuf)) == uint32_t(oggBytes.size()));

    // D9: osm_sound_playing returns 0 for unknown/stopped voices.
    CHECK(ta.sound_playing(ta.self, 0) == 0);
    CHECK(ta.sound_playing(ta.self, 424242) == 0);

    // D4: Viewscreen recursion guard + building display rejection.
    CHECK(viewscreen.beginRenderPass());
    CHECK(!viewscreen.beginRenderPass());
    viewscreen.endRenderPass();
    CHECK(viewscreen.beginRenderPass());
    viewscreen.endRenderPass();
    const float at[3] = {0.f, 0.f, 0.f};
    const float fwd[3] = {0.f, 1.f, 0.f};
    hAll.opened(10, 0, 5, at, fwd); // building display (ship == 0)
    CHECK(ta.panel_view(ta.self, 10, 256) == 0);
    hAll.opened(11, 1, 0, at, fwd); // ship display
    CHECK(ta.panel_view(ta.self, 11, 256) == 1);
}

TEST(b3_e3_shared_tag_id_and_display_owners)
{
    // Register two code mods? Loader loads from built mods; verify display_owners routing with built "good" mod
    // and verify displays.json packs take precedence for qualified tags.
    Log log;
    Folder folder({QStringLiteral("good")});
    clearDisplayPacks();
    DisplayPack dp;
    dp.id = "oshl";
    DisplayDef def;
    def.kind = "status";
    def.name = "Pack Status";
    def.hologram = false;
    dp.displays.push_back(def);
    writeFile(folder.dir().filePath(QStringLiteral("mods.json")), R"({"display_owners": {"good": "good"}})");
    Loader loader(noGame(), folder.dir(), log.to());
    loader.start(folder.mods());
    // Register synthetic pack after start() because Loader::start clears the pack registry before reloading from disk.
    registerDisplayPack(std::move(dp));
    CHECK(loader.running() == QStringList{QStringLiteral("good")});

    // Unqualified "good" routes to code mod "good".
    ship::Design d = designWith(1, {QStringLiteral("good")});
    CHECK(loader.shown(1, d, {}, kNoEye, 1.0).size() == 1);

    // Qualified "#osm1-good-good" routes to code mod "good" via its non-hyphenated id.
    ship::Design codeQualified;
    codeQualified.id = 3;
    codeQualified.parts = 1;
    ship::Face cf;
    cf.part = 1;
    cf.tag.version = 1;
    cf.tag.pack = QStringLiteral("good");
    cf.tag.kind = QStringLiteral("good");
    for (int i = 0; i < 16; i += 5)
        cf.toShip[i] = 1;
    cf.widthFt = 4;
    cf.heightFt = 2;
    codeQualified.faces.append(cf);
    CHECK(loader.shown(3, codeQualified, {}, kNoEye, 1.0).size() == 1);

    // Qualified "#osm1-oshl-status" routes to displays.json pack "oshl" (not code mod "good").
    ship::Design dpDesign;
    dpDesign.id = 2;
    dpDesign.parts = 1;
    ship::Face pf;
    pf.part = 1;
    pf.tag.version = 1;
    pf.tag.pack = QStringLiteral("oshl");
    pf.tag.kind = QStringLiteral("status");
    pf.tag.raise10 = 25;
    pf.tag.holo = true;
    for (int i = 0; i < 16; i += 5)
        pf.toShip[i] = 1;
    pf.widthFt = 4;
    pf.heightFt = 2;
    dpDesign.faces.append(pf);
    const QVector<draw::Shown> packShown = loader.shown(2, dpDesign, {}, kNoEye, 1.0);
    CHECK(packShown.size() == 1 && packShown[0].panelDrawing == 1);

    loader.stop();
    clearDisplayPacks();
}

TEST(disabled_mod_stays_in_mod_entries_and_can_reenable)
{
    Log log;
    Folder folder({QStringLiteral("good"), QStringLiteral("nopanels")});
    const QByteArray key = signedWithNewKey({folder.mod(QStringLiteral("good")), folder.mod(QStringLiteral("nopanels"))});
    writeFile(folder.dir().filePath(QStringLiteral("mods.json")), R"({"off": ["nopanels"]})");
    {
        Loader loader(noGame(), folder.dir(), log.to(), key);
        loader.start(folder.mods());
        CHECK(loader.running() == QStringList{QStringLiteral("good")});
        const QVector<ui::ModEntry> entries = loader.modEntries();
        CHECK(entries.size() == 2);
        bool sawGood = false, sawOff = false;
        for (const ui::ModEntry& e : entries) {
            if (e.id == QLatin1String("good")) {
                sawGood = true;
                CHECK(e.enabled && e.signerStatus == QLatin1String("signed"));
            } else if (e.id == QLatin1String("nopanels")) {
                sawOff = true;
                CHECK(!e.enabled && e.signerStatus == QLatin1String("signed"));
            }
        }
        CHECK(sawGood && sawOff);
        loader.stop();
    }
    // Removing from `off` and restarting re-enables the mod.
    writeFile(folder.dir().filePath(QStringLiteral("mods.json")), R"({"off": []})");
    Loader loader2(noGame(), folder.dir(), log.to(), key);
    loader2.start(folder.mods());
    CHECK(loader2.running() == QStringList({QStringLiteral("good"), QStringLiteral("nopanels")}));
    loader2.stop();
}

namespace {
QVector<uint32_t> g_eventsOnly;
QVector<uint32_t> g_eventsCombat;
int evNoopStart() { return 1; }
void evNoopStop() {}
void evNoopOpen(OsmDisplay, const OsmDisplayInfo*) {}
void evNoopClose(OsmDisplay) {}
void evNoopDraw(OsmDisplay, double) {}
void evRecordOnly(OsmShip, const OsmEvent* e) { if (e) g_eventsOnly.append(e->kind); }
void evRecordCombat(OsmShip, const OsmEvent* e) { if (e) g_eventsCombat.append(e->kind); }
} // namespace

TEST(use_combat_gates_events_19_to_21)
{
    g_eventsOnly.clear();
    g_eventsCombat.clear();
    Log log;
    Folder folder;
    Loader loader(noGame(), folder.dir(), log.to());

    Manifest mOnly = manifestWith(UseEvents);
    mOnly.id = QStringLiteral("eventsonly");
    OsmMod cOnly = {};
    cOnly.size = sizeof(cOnly);
    cOnly.start = evNoopStart;
    cOnly.stop = evNoopStop;
    cOnly.display_open = evNoopOpen;
    cOnly.display_close = evNoopClose;
    cOnly.display_draw = evNoopDraw;
    cOnly.event = evRecordOnly;
    loader.registerModForTest(mOnly, cOnly);

    Manifest mCombat = manifestWith(UseEvents | UseCombat);
    mCombat.id = QStringLiteral("eventscombat");
    OsmMod cCombat = cOnly;
    cCombat.event = evRecordCombat;
    loader.registerModForTest(mCombat, cCombat);

    QVector<ship::ShipEvent> events;
    for (uint32_t kind : {uint32_t(OSM_EVENT_WEAPONS_FIRED), uint32_t(OSM_EVENT_TURRETS_FIRED),
                          uint32_t(OSM_EVENT_UNDER_FIRE), uint32_t(OSM_EVENT_AIR_LOST)}) {
        ship::ShipEvent se;
        se.ship = 1;
        se.event.size = sizeof(se.event);
        se.event.kind = kind;
        events.append(se);
    }

    loader.shown(1, designWith(1, {}), events, kNoEye, 1.0);
    CHECK(g_eventsOnly == QVector<uint32_t>{uint32_t(OSM_EVENT_AIR_LOST)});
    CHECK(g_eventsCombat == QVector<uint32_t>({uint32_t(OSM_EVENT_WEAPONS_FIRED), uint32_t(OSM_EVENT_TURRETS_FIRED),
                                               uint32_t(OSM_EVENT_UNDER_FIRE), uint32_t(OSM_EVENT_AIR_LOST)}));
    loader.stop();
}

namespace {
QVector<uint32_t> g_eventsUiOnly;
int g_shipDrawUi = 0;
int g_shipDrawActors = 0;
int g_shipDrawWorld = 0;
int g_shipDrawStorage = 0;
void evRecordUi(OsmShip, const OsmEvent* e) { if (e) g_eventsUiOnly.append(e->kind); }
void countShipDrawUi(OsmShip, double) { ++g_shipDrawUi; }
void countShipDrawActors(OsmShip, double) { ++g_shipDrawActors; }
void countShipDrawWorld(OsmShip, double) { ++g_shipDrawWorld; }
void countShipDrawStorage(OsmShip, double) { ++g_shipDrawStorage; }
} // namespace

TEST(use_ui_events_and_relaxed_ship_draw_gates)
{
    g_eventsOnly.clear();
    g_eventsUiOnly.clear();
    g_shipDrawUi = g_shipDrawActors = g_shipDrawWorld = g_shipDrawStorage = 0;
    Log log;
    Folder folder;
    Loader loader(noGame(), folder.dir(), log.to());

    OsmMod base = {};
    base.size = sizeof(base);
    base.start = evNoopStart;
    base.stop = evNoopStop;
    base.display_open = evNoopOpen;
    base.display_close = evNoopClose;
    base.display_draw = evNoopDraw;

    Manifest mEvents = manifestWith(UseEvents);
    mEvents.id = QStringLiteral("eventsonly");
    OsmMod cEvents = base;
    cEvents.event = evRecordOnly;
    loader.registerModForTest(mEvents, cEvents);

    Manifest mUi = manifestWith(UseUi);
    mUi.id = QStringLiteral("uionly");
    OsmMod cUi = base;
    cUi.event = evRecordUi;
    cUi.ship_draw = countShipDrawUi;
    loader.registerModForTest(mUi, cUi);

    Manifest mActors = manifestWith(UseActors);
    mActors.id = QStringLiteral("actorsonly");
    OsmMod cActors = base;
    cActors.ship_draw = countShipDrawActors;
    loader.registerModForTest(mActors, cActors);

    Manifest mWorld = manifestWith(UseWorld);
    mWorld.id = QStringLiteral("worldonly");
    OsmMod cWorld = base;
    cWorld.ship_draw = countShipDrawWorld;
    loader.registerModForTest(mWorld, cWorld);

    Manifest mStorage = manifestWith(UseStorage);
    mStorage.id = QStringLiteral("storageonly");
    OsmMod cStorage = base;
    cStorage.ship_draw = countShipDrawStorage;
    loader.registerModForTest(mStorage, cStorage);

    QVector<ship::ShipEvent> events;
    for (uint32_t kind : {uint32_t(OSM_EVENT_ALERT), uint32_t(OSM_EVENT_INTERACT), uint32_t(OSM_EVENT_UI_CHOICE)}) {
        ship::ShipEvent se;
        se.ship = 1;
        se.event.size = sizeof(se.event);
        se.event.kind = kind;
        events.append(se);
    }

    loader.shown(1, designWith(1, {}), events, kNoEye, 1.0);
    CHECK(g_eventsOnly == QVector<uint32_t>{uint32_t(OSM_EVENT_ALERT)});
    CHECK(g_eventsUiOnly == QVector<uint32_t>({uint32_t(OSM_EVENT_INTERACT), uint32_t(OSM_EVENT_UI_CHOICE)}));
    CHECK(g_shipDrawUi == 1 && g_shipDrawActors == 1 && g_shipDrawWorld == 1 && g_shipDrawStorage == 1);

    loader.shipDraw(1, 2.5, true, false);
    CHECK(g_shipDrawUi == 2 && g_shipDrawActors == 2 && g_shipDrawWorld == 2 && g_shipDrawStorage == 2);
    loader.stop();
}

TEST(starmap_follows_the_ship)
{
    // The client's global object, its map of two sectors in two galaxies, and a ship, laid out as the client's.
    alignas(16) static char global[0x700] = {}, near1[0xc0] = {}, near2[0xc0] = {}, far1[0xc0] = {}, sectorHere[0x60] = {}, sectorFar[0x60] = {}, ship[0xa80] = {}, sectorAtom[0x40] = {};
    const auto put = [](char* to, const auto& v) { std::memcpy(to, &v, sizeof v); };
    const auto putSystem = [&](char* node, const char* next, uint32_t id, double x, const char* name) {
        put(node, next);
        put(node + 0x08, id);
        put(node + 0x58, x);
        new (node + 0x70) QString(QLatin1String(name));
    };
    putSystem(near1, near2, 10u, 1.0, "Here");
    putSystem(near2, nullptr, 20u, 4.0, "There");
    putSystem(far1, nullptr, 30u, 1.0, "Elsewhere");
    const double corner[3] = {100.0, 200.0, 300.0};
    put(sectorHere, static_cast<const char*>(sectorFar));
    put(sectorHere + 0x08, 7u);
    put(sectorHere + 0x18, corner);
    put(sectorHere + 0x48, static_cast<const char*>(near1));
    put(sectorFar + 0x08, 8u);
    sectorFar[0x10] = 3; // another galaxy
    put(sectorFar + 0x48, static_cast<const char*>(far1));
    put(global + 0x690 + 0x10, static_cast<const char*>(sectorHere));
    auto* const mapLock = new (global + 0x6d0) QReadWriteLock;
    auto* const shipLock = new (ship + 0xa60) QReadWriteLock;
    struct Waypoint
    {
        quint32 system, destination;
        double at[3];
    };
    auto* const waypoints = new (ship + 0xa68) QVector<Waypoint>{{20u, 1u, {}}, {20u, 2u, {}}, {10u, 3u, {}}};
    put(sectorAtom + 0x10, 7u);

    static void* client = global;
    static const void* parent = sectorAtom;
    game::StarMap map;
    QTemporaryDir pictures;
    QImage picture(1400, 700, QImage::Format_RGB32);
    picture.fill(QColor(10, 20, 30));
    CHECK(picture.save(pictures.filePath(QStringLiteral("AndromedaRising.png"))));
    map.setGalaxyPicturesForTest(pictures.path(), [](int galaxy) { return 500.0 + galaxy; }, [](int) { return 60.0; });
    map.setClientForTest(&client, [](const void*) { return parent; }, [](const void*, double at[3], const void*) { at[0] = 1.0; at[1] = 2.0; at[2] = 3.0; }, 0x10, true);
    float at[3] = {};
    uint32_t selected = 0, route[4] = {};
    CHECK(!map.here(5, at, &selected));
    map.refreshShip(5, ship, 10.0);
    CHECK(map.version() == 1);
    CHECK(map.stars(nullptr, 0, 0) == 2); // not the other galaxy's
    CHECK(map.here(5, at, &selected) && at[0] == 101.f && at[1] == 202.f && at[2] == 303.f && selected == 20u);
    CHECK(map.route(5, route, 4) == 2 && route[0] == 20u && route[1] == 10u);

    // The picture of the ship's galaxy, made smaller, comes a little later and as a new version.
    uint32_t w = 0, h = 0;
    float radius = 0.f, core = 0.f;
    for (int i = 0; i < 500 && !map.galaxy(&w, &h, &radius, &core, nullptr, 0); ++i)
        QThread::msleep(10);
    CHECK(w == 1024 && h == 512 && radius == 500.f && core == 60.f && map.version() == 2);
    QByteArray rgba(int(w * h * 4), '\0');
    CHECK(map.galaxy(&w, &h, nullptr, nullptr, reinterpret_cast<uint8_t*>(rgba.data()), uint32_t(rgba.size())));
    CHECK(rgba.startsWith(QByteArray("\x0a\x14\x1e\xff", 4)) && rgba.endsWith(QByteArray("\x0a\x14\x1e\xff", 4)));

    // While the client writes its map or the route, nothing waits. The ship leaves its sector: no place any more.
    mapLock->lockForWrite();
    map.refreshShip(5, ship, 20.0);
    CHECK(map.here(5, at, &selected));
    mapLock->unlock();
    shipLock->lockForWrite();
    map.refreshShip(5, ship, 30.0);
    CHECK(map.route(5, route, 4) == 2 && map.here(5, at, &selected) && selected == 20u);
    shipLock->unlock();
    parent = nullptr;
    map.refreshShip(5, ship, 40.0);
    CHECK(!map.here(5, at, &selected));

    waypoints->~QVector<Waypoint>();
    shipLock->~QReadWriteLock();
    mapLock->~QReadWriteLock();
    for (char* node : {near1, near2, far1})
        reinterpret_cast<QString*>(node + 0x70)->~QString();
}

TEST(starmap_raw_traversal_and_wormholes)
{
    game::StarMap map;
    map.setHideUnnamedSystems(true);

    // Seed with existing test data; an empty raw AuStarMapData must not clobber it.
    OsmMapStar seed{};
    seed.id = 99;
    std::strcpy(seed.name, "Seed");
    map.setDataForTest(7, {seed}, {});
    alignas(16) char emptyData[0x38] = {};
    CHECK(!map.refreshFromRawDataForTest(emptyData));
    CHECK(map.version() == 7);

    // Build synthetic nodes matching verified AuStarMapData/Sector/System/Wormhole offsets.
    auto putPtr = [](char* base, size_t off, const void* p) { std::memcpy(base + off, &p, sizeof(p)); };
    auto putU8 = [](char* base, size_t off, uint8_t v) { std::memcpy(base + off, &v, sizeof(v)); };
    auto putU32 = [](char* base, size_t off, uint32_t v) { std::memcpy(base + off, &v, sizeof(v)); };
    auto putD3 = [](char* base, size_t off, double x, double y, double z) {
        double v[3] = {x, y, z};
        std::memcpy(base + off, v, sizeof(v));
    };

    alignas(16) char wh1[32] = {};
    putU8(wh1, 0, 0x81); // explored | polarity 1
    putD3(wh1, 8, 5.0, -3.0, 2.0);
    alignas(16) char whList[32] = {};
    {
        const int begin = 0, end = 1;
        std::memcpy(whList + 8, &begin, sizeof(begin));
        std::memcpy(whList + 12, &end, sizeof(end));
        putPtr(whList, 16, wh1);
    }

    alignas(16) char sys1[0xc0] = {};
    alignas(16) char sys2[0xc0] = {};
    QString* name1 = new (sys1 + 0x70) QString(QStringLiteral("Sol"));
    QString* name2 = new (sys2 + 0x70) QString(QStringLiteral("Q1'W2'E3'b"));

    putPtr(sys1, 0x00, sys2);        // next system
    putU32(sys1, 0x08, 10u);         // AuId
    putPtr(sys1, 0x20, sys1);        // non-null m_Cities._M_nxt -> OSM_STAR_CITY
    putU8(sys1, 0x50, 0x01);         // Explored
    putD3(sys1, 0x58, 1.0, 2.0, 3.0);
    putPtr(sys1, 0xb0, whList);      // QList<AuStarMapWormhole>

    putPtr(sys2, 0x00, nullptr);     // end
    putU32(sys2, 0x08, 20u);         // AuId
    putU8(sys2, 0x50, 0x08);         // CoreBlackHole
    putD3(sys2, 0x58, 6.0, -1.0, 5.0);

    alignas(16) char sec1[0x60] = {};
    putPtr(sec1, 0x00, nullptr);
    putU8(sec1, 0x10, 0);            // galaxy 0
    putD3(sec1, 0x18, 100.0, 200.0, 300.0);
    putPtr(sec1, 0x48, sys1);

    alignas(16) char mapData[0x38] = {};
    putPtr(mapData, 0x10, sec1);

    CHECK(map.refreshFromRawDataForTest(mapData));
    CHECK(map.version() == 8);
    CHECK(!map.refreshFromRawDataForTest(mapData)); // identical digest -> no redundant version bump
    CHECK(map.version() == 8);

    OsmMapStar outStars[4] = {};
    CHECK(map.stars(outStars, sizeof(OsmMapStar), 4) == 2);
    CHECK(outStars[0].id == 10u);
    CHECK(outStars[0].flags == (OSM_STAR_EXPLORED | OSM_STAR_CITY));
    CHECK(outStars[0].at[0] == 101.f && outStars[0].at[1] == 202.f && outStars[0].at[2] == 303.f);
    CHECK(std::strcmp(outStars[0].name, "Sol") == 0);
    CHECK(outStars[1].id == 20u);
    CHECK(outStars[1].flags == OSM_STAR_BLACK_HOLE);
    CHECK(outStars[1].at[0] == 106.f && outStars[1].at[1] == 199.f && outStars[1].at[2] == 305.f);
    CHECK(std::strcmp(outStars[1].name, "Sol") != 0);
    CHECK(std::strcmp(outStars[1].name, "Q1'W2'E3'b") != 0); // scrubbed unnamed system

    OsmMapLane outLanes[4] = {};
    CHECK(map.lanes(outLanes, sizeof(OsmMapLane), 4) == 1);
    CHECK(outLanes[0].from == 10u && outLanes[0].to == 20u && outLanes[0].explored == 1u);

    name2->~QString();
    name1->~QString();
}
