// SPDX-License-Identifier: MIT
#include "loader.h"

#include "core/binding.h"
#include "core/mixins.h"
#include "display_packs.h"
#include "game/faces.h"
#include "modlimits.h"
#include "os/os.h"
#include "wasm_mod.h"
#include "words.h"

#include <QApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QSaveFile>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <link.h>
#endif

namespace mods {

namespace {

QByteArray readAll(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QStringList stringsOf(const QJsonObject& in, const char* name, QStringList* wrong)
{
    const QJsonValue v = in.value(QLatin1String(name));
    QStringList all;
    if (!v.isUndefined() && !v.isArray())
        *wrong << QStringLiteral("`%1` isn't a list").arg(QLatin1String(name));
    const QJsonArray list = v.toArray();
    for (const QJsonValue& one : list) {
        if (one.isString())
            all << one.toString();
        else
            *wrong << QStringLiteral("`%1` has something that isn't text").arg(QLatin1String(name));
    }
    return all;
}

QStringList devDirsFromEnv()
{
    const QByteArray raw = qgetenv("DRYDOCK_DEV_MODS_DIRS");
    if (raw.isEmpty())
        return {};
    const QString text = QString::fromLocal8Bit(raw);
    QStringList out;
    for (const QString& part : text.split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty())
            out << trimmed;
    }
    return out;
}

void showUnsigned(const QString& host, const QStringList& names)
{
    if (!qobject_cast<QApplication*>(QCoreApplication::instance()))
        return;
    auto* box = new QMessageBox(QMessageBox::Information, QString::fromUtf8(words::kTitle), QString::fromUtf8(words::kNoConnection).arg(host), QMessageBox::Ok, QApplication::activeWindow());
    box->setInformativeText(QString::fromUtf8(words::kUnsignedMods).arg(names.join(QStringLiteral(", "))));
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setModal(false);
    box->show();
}

template <size_t N> void putText(char (&to)[N], const QString& text)
{
    QByteArray bytes = text.toUtf8();
    int n = std::min(bytes.size(), int(N) - 1);
    while (n && n < bytes.size() && (uint8_t(bytes.at(n)) & 0xc0) == 0x80)
        n--;
    std::memcpy(to, bytes.constData(), size_t(n));
    to[n] = 0;
}

QString platformBinaryOf(const Manifest& m)
{
#ifdef _WIN32
    return m.native;
#else
    return m.nativeLinux;
#endif
}

enum class RuntimeChoice { None, Wasm, Native };

RuntimeChoice chooseRuntime(const Manifest& m)
{
    const QString nativeName = platformBinaryOf(m);
    if (m.uses & UseMixins)
        return nativeName.isEmpty() ? RuntimeChoice::None : RuntimeChoice::Native;
    const bool preferNative = qgetenv("DRYDOCK_PREFER_NATIVE") == "1";
    const QString wasmName = m.wasmBinary();
    if (preferNative && !nativeName.isEmpty())
        return RuntimeChoice::Native;
    if (!wasmName.isEmpty())
        return RuntimeChoice::Wasm;
    if (!nativeName.isEmpty())
        return RuntimeChoice::Native;
    return RuntimeChoice::None;
}

} // namespace

bool isModEnabled(const Manifest& mod, const Settings& settings)
{
    if (settings.off.contains(mod.id))
        return false;
    if (!mod.defaultEnabled)
        return settings.on.contains(mod.id);
    return true;
}

Settings readSettings(const QByteArray& json, QString* why)
{
    why->clear();
    Settings s;
    if (json.trimmed().isEmpty())
        return s;
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &error);
    if (!doc.isObject()) {
        *why = error.error == QJsonParseError::NoError ? QStringLiteral("it isn't an object") : error.errorString();
        return s;
    }
    const QJsonObject all = doc.object();
    QStringList wrong;
    s.off = stringsOf(all, "off", &wrong);
    s.on = stringsOf(all, "on", &wrong);
    s.devFolders = stringsOf(all, "devFolders", &wrong);
    const QStringList servers = stringsOf(all, "servers", &wrong);
    for (const QString& one : servers) {
        if (mayConnect(one, {one}))
            s.servers << one;
        else
            wrong << QStringLiteral("%1 on `servers` isn't a private IPv4 address").arg(one);
    }
    const QJsonValue hideUnnamed = all.value(QStringLiteral("hide_unnamed_systems"));
    if (!hideUnnamed.isUndefined()) {
        if (hideUnnamed.isBool())
            s.hideUnnamedSystems = hideUnnamed.toBool();
        else
            wrong << QStringLiteral("`hide_unnamed_systems` isn't a boolean");
    }
    const QJsonValue owners = all.value(QStringLiteral("display_owners"));
    if (!owners.isUndefined() && !owners.isObject())
        wrong << QStringLiteral("`display_owners` isn't an object");
    const QJsonObject ownerObj = owners.toObject();
    for (auto it = ownerObj.begin(); it != ownerObj.end(); ++it) {
        if (it.value().isString())
            s.displayOwners.insert(it.key(), it.value().toString());
        else
            wrong << QStringLiteral("`display_owners.%1` isn't text").arg(it.key());
    }
    const QJsonValue options = all.value(QStringLiteral("options"));
    if (!options.isUndefined() && !options.isObject())
        wrong << QStringLiteral("`options` isn't an object");
    const QJsonObject byMod = options.toObject();
    for (auto mod = byMod.begin(); mod != byMod.end(); ++mod) {
        if (!mod.value().isObject()) {
            wrong << QStringLiteral("`options` of %1 isn't an object").arg(mod.key());
            continue;
        }
        const QJsonObject chosen = mod.value().toObject();
        for (auto o = chosen.begin(); o != chosen.end(); ++o) {
            if (o.value().isString())
                s.options[mod.key()].insert(o.key(), o.value().toString());
            else
                wrong << QStringLiteral("the option %1 of %2 isn't text").arg(o.key(), mod.key());
        }
    }
    *why = wrong.join(QStringLiteral("; "));
    return s;
}

QByteArray writeSettings(const QByteArray& was, const QStringList& off)
{
    QJsonObject all = QJsonDocument::fromJson(was).object();
    all.insert(QStringLiteral("off"), QJsonArray::fromStringList(off));
    return QJsonDocument(all).toJson(QJsonDocument::Indented);
}

QByteArray writeSettings(const QByteArray& was, const QStringList& off, const QStringList& on)
{
    QJsonObject all = QJsonDocument::fromJson(was).object();
    all.insert(QStringLiteral("off"), QJsonArray::fromStringList(off));
    all.insert(QStringLiteral("on"), QJsonArray::fromStringList(on));
    return QJsonDocument(all).toJson(QJsonDocument::Indented);
}

Loader::Loader(const Binding& game, const QDir& hookFolder, std::function<void(const QString&)> log, const QByteArray& publicKey)
    : m_game(game), m_folder(hookFolder), m_log(std::move(log)), m_publicKey(publicKey),
      m_useTrustedKeys(publicKey == QByteArray::fromHex(kModsKeyHex)),
      m_thread(os::currentThreadId()), m_note(hookFolder), m_audio(&m_packs),
      m_storage(QDir(hookFolder.filePath(QStringLiteral("storage")))), m_painter(m_log)
{
    m_actors.setPacks(&m_packs);
    m_actors.setParts(&m_parts);
    m_mixins = std::make_unique<core::Mixins>(core::functionsOf(m_game), m_log);
    if (m_game.build()) {
        m_ships = std::make_unique<ship::Ships>(m_game);
        m_hulls = std::make_unique<ship::Hulls>(m_game, m_log);
    }
    m_worldNav.setShips(m_ships.get());
    m_worldNav.setBuildings(&m_buildings);
    m_npcHud.setClock([this] { return nowSec(); });
    m_playerInput.setOwnedHooks(&m_npcHud, [this](const QString& ownerMod, uint32_t kind, uint32_t actorId, uint32_t choice) {
        dispatchUiEvent(ownerMod, kind, actorId, choice);
    });
    m_clock.start();
    m_idle.setInterval(int(limits::kForgetAfter * 1000 / 2));
    QObject::connect(&m_idle, &QTimer::timeout, &m_idle, [this] { idle(); });
}

Loader::~Loader() = default;

void Loader::stopModResources(const QString& id)
{
    m_audio.stopMod(id);
    m_lights.stopMod(id);
    m_parts.stopMod(id);
    m_actors.stopMod(id);
    m_npcHud.stopMod(id);
    m_serverActors.stopMod(id);
    m_storage.stopMod(id);
    m_shipDrawPace.remove(id);
    m_buildingDrawNext.remove(id);
}

template <class F> void Loader::call(Running& mod, F&& f)
{
    if (mod.isOut)
        return;
    struct Inside
    {
        CrashNote::Running note;
        Host& host;
        Inside(CrashNote& n, Running& m) : note(n, m.manifest.id), host(*m.host) { host.enter(); }
        ~Inside() { host.leave(); }
    };
    QString why;
    try {
        const Inside inside(m_note, mod);
        f();
        return;
    } catch (const std::exception& e) {
        why = QString::fromLocal8Bit(e.what());
    } catch (...) {
        why = QStringLiteral("no word of what");
    }
    mod.isOut = true;
    if (mod.wasm)
        mod.wasm->abandon();
    mod.wasm.reset();
    stopModResources(mod.manifest.id);
    refreshRuntimeHiddenPrefixes();
    m_log(QStringLiteral("%1: off until the next start, because it threw an error: %2").arg(mod.manifest.id, why));
}

template <class F> void Loader::callWasm(Running& mod, F&& f)
{
    if (mod.isOut || !mod.wasm)
        return;
    QString err;
    bool ok = false;
    call(mod, [&] { ok = f(*mod.wasm, &err); });
    if (!ok && !mod.isOut) {
        mod.isOut = true;
        if (mod.wasm)
            mod.wasm->abandon();
        mod.wasm.reset();
        stopModResources(mod.manifest.id);
        refreshRuntimeHiddenPrefixes();
        m_log(QStringLiteral("%1: off until the next start, because [wasm] %2")
                  .arg(mod.manifest.id, err.isEmpty() ? QStringLiteral("trapped or timed out") : err));
    }
}

void Loader::readFolder()
{
    const QString path = m_folder.filePath(QStringLiteral("mods.json"));
    QByteArray json = readAll(path);
    QString why;
    m_settings = readSettings(json, &why);
    if (!why.isEmpty())
        m_log(QStringLiteral("mods.json: %1").arg(why));
    applyPrivacySettings();

    if (!m_note.isKept())
        m_log(QStringLiteral("the hook's folder can't be written into, so a mod that ends the game isn't turned off"));
    QStringList fresh;
    const QStringList last = m_note.takeLast();
    for (const QString& mod : last)
        if (!m_settings.off.contains(mod))
            fresh << mod;
    if (fresh.isEmpty())
        return;
    m_settings.off << fresh;
    if (!json.trimmed().isEmpty() && !QJsonDocument::fromJson(json).isObject()) {
        QFile::rename(path, m_folder.filePath(QStringLiteral("mods-%1.json").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")))));
        json.clear();
    }
    QSaveFile f(path);
    const QByteArray bytes = writeSettings(json, m_settings.off);
    const bool isWritten = f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
    for (const QString& mod : qAsConst(fresh))
        m_log(QStringLiteral("%1: turned off, because the game ended while it was at work. To try it again, take it off `off` in mods.json%2")
                  .arg(mod, isWritten ? QString() : QStringLiteral(" (mods.json couldn't be written, so this is for now alone)")));
}

void Loader::applyPrivacySettings()
{
    if (m_ships)
        m_ships->setHideUnnamedSystems(m_settings.hideUnnamedSystems);
    m_starmap.setHideUnnamedSystems(m_settings.hideUnnamedSystems);
}

ship::Kinds Loader::currentKinds() const
{
    ship::Kinds kinds;
    for (const auto& mod : m_running) {
        if (mod->isOut)
            continue;
        for (const DisplayKind& d : mod->manifest.displays) {
            if (!kinds.contains(d.kind))
                kinds.insert(d.kind, d.hologram);
            if (!mod->manifest.tagId.isEmpty())
                kinds.insert(mod->manifest.tagId + QLatin1Char(':') + d.kind, d.hologram);
            if (!mod->manifest.id.contains(QLatin1Char('-')))
                kinds.insert(mod->manifest.id + QLatin1Char(':') + d.kind, d.hologram);
        }
    }
    return kinds;
}

void Loader::refreshRuntimeHiddenPrefixes()
{
    QSet<QString> next;
    for (const auto& mod : m_running) {
        if (mod->isOut)
            continue;
        for (const QString& p : qAsConst(mod->manifest.runtimeHiddenPrefixes)) {
            if (!p.isEmpty())
                next.insert(p);
        }
    }
    if (next == m_runtimeHiddenPrefixes) {
        ship::setRuntimeHiddenPrefixes(next);
        return;
    }
    m_runtimeHiddenPrefixes = std::move(next);
    ship::setRuntimeHiddenPrefixes(m_runtimeHiddenPrefixes);
    ++m_hiddenGen;
    m_designsDirty = true;
}

QHash<QString, QString> Loader::resolveOptionsFor(const Manifest& mod) const
{
    const QHash<QString, QString> raw = m_settings.options.value(mod.id);
    QHash<QString, QString> resolved;
    for (const Option& o : mod.options) {
        const QString val = raw.value(o.id);
        if (o.type == QLatin1String("pack-ref")) {
            const bool valid = !val.isEmpty() && m_packs.list(o.packType).contains(val);
            if (valid)
                resolved.insert(o.id, val);
            else if (!o.byDefault.isEmpty())
                resolved.insert(o.id, o.byDefault);
        } else if (o.type == QLatin1String("folder")) {
            // Kept strictly internal to the host (for FolderSandbox & MusicPlayer); Host::Calls::option never leaks OS paths.
            if (!val.trimmed().isEmpty())
                resolved.insert(o.id, val.trimmed());
        } else {
            if (!val.isEmpty())
                resolved.insert(o.id, val);
        }
    }
    return resolved;
}

void Loader::reloadSettings()
{
    QString why;
    const QByteArray json = readAll(m_folder.filePath(QStringLiteral("mods.json")));
    Settings next = readSettings(json, &why);
    if (!why.isEmpty())
        m_log(QStringLiteral("mods.json: %1").arg(why));
    m_settings = std::move(next);
    applyPrivacySettings();
    for (auto& mod : m_running) {
        if (mod->host)
            mod->host->setOptions(resolveOptionsFor(mod->manifest));
    }
}

QVector<ui::ModEntry> Loader::modEntries() const
{
    QVector<ui::ModEntry> out;
    const auto toEntry = [](const Manifest& m, Signed sig, const QString& signerLabel, bool enabled) {
        ui::ModEntry e;
        e.id = m.id;
        e.name = m.name;
        e.version = m.version;
        e.signerStatus = sig == Signed::Yes ? QStringLiteral("signed")
                         : sig == Signed::Broken ? QStringLiteral("broken")
                                                 : QStringLiteral("unsigned");
        e.signerLabel = signerLabel;
        e.isCodeMod = !m.isAssets();
        e.enabled = enabled;
        for (const DisplayKind& dk : m.displays)
            e.displayKinds.append(dk.kind);
        for (const Option& o : m.options) {
            ui::ModOptionSpec spec;
            spec.id = o.id;
            spec.name = o.name;
            spec.type = o.type;
            spec.packType = o.packType;
            spec.byDefault = o.byDefault;
            for (const Choice& c : o.choices)
                spec.choices.append(qMakePair(c.value, c.name));
            e.options.append(std::move(spec));
        }
        return e;
    };
    for (const auto& mod : m_running)
        out.append(toEntry(mod->manifest, mod->isSigned, mod->signerLabel, isModEnabled(mod->manifest, m_settings)));
    for (const Found& f : m_skippedMods)
        out.append(toEntry(f.manifest, f.isSigned, f.signerLabel, isModEnabled(f.manifest, m_settings)));
    return out;
}

QVector<ui::PackEntry> Loader::packEntries() const
{
    QVector<ui::PackEntry> out;
    for (const Found& f : m_packMeta) {
        ui::PackEntry p;
        p.id = f.manifest.id;
        p.name = f.manifest.name;
        p.packType = f.manifest.packType;
        out.append(std::move(p));
    }
    return out;
}

void Loader::registerModForTest(const Manifest& manifest, const OsmMod& calls)
{
    auto mod = std::make_unique<Running>();
    mod->manifest = manifest;
    mod->isSigned = Signed::Yes;
    mod->calls = calls;
    Host::Needs needs;
    needs.ships = m_ships.get();
    needs.buildings = &m_buildings;
    needs.parts = &m_parts;
    needs.storage = &m_storage;
    needs.serverActors = &m_serverActors;
    needs.actors = &m_actors;
    needs.npcHud = &m_npcHud;
    needs.now = [this] { return double(m_clock.nsecsElapsed()) / 1e9; };
    needs.log = m_log;
    mod->host = std::make_unique<Host>(manifest, std::move(needs));
    mod->since.start();
    if (!mod->manifest.displays.isEmpty() ||
        (mod->manifest.uses & (UseShip | UseShape | UseContacts | UseEvents | UseEffects | UseLights | UseParts | UseCombat | UseView | UseStarmap | UseActors | UseWorld | UseUi | UseStorage)))
        m_wantsShips = true;
    m_running.push_back(std::move(mod));
    refreshRuntimeHiddenPrefixes();
}

std::vector<Loader::Found> Loader::find(const QDir& mods)
{
    std::vector<Found> all;
    QSet<QString> seenIds;
    const auto inspectOne = [&](const QDir& folder, const QString& label, bool forceUnsigned, bool requireDirName) {
        const auto leaveOut = [&](const QString& why) { m_log(QStringLiteral("%1: not loaded, %2").arg(label, why)); };
        const bool offByLabel = m_settings.off.contains(label);
        const auto keepSkipped = [&](Found&& skipped) {
            if (!seenIds.contains(skipped.manifest.id)) {
                seenIds.insert(skipped.manifest.id);
                m_skippedMods.append(std::move(skipped));
            }
        };
        Found f;
        f.folder = folder;
        const QString path = f.folder.filePath(QStringLiteral("mod.json"));
        if (!QFile::exists(path)) {
            leaveOut(offByLabel ? QStringLiteral("it is on `off` in mods.json") : QStringLiteral("it has no mod.json"));
            return;
        }
        QString why;
        if (forceUnsigned) {
            f.isSigned = Signed::No;
        } else if (m_useTrustedKeys) {
            f.isSigned = checkModTrusted(f.folder, &why, &f.signerLabel);
            if (f.isSigned == Signed::Broken) {
                if (offByLabel) {
                    if (const std::optional<Manifest> manifest = readManifest(readAll(path), &why)) {
                        f.manifest = *manifest;
                        if (!requireDirName || f.manifest.id == label)
                            keepSkipped(std::move(f));
                    }
                    leaveOut(QStringLiteral("it is on `off` in mods.json"));
                } else {
                    leaveOut(QStringLiteral("it is broken: %1").arg(why));
                }
                return;
            }
        } else {
            f.isSigned = checkMod(f.folder, m_publicKey, &why, &f.signerLabel);
            if (f.isSigned == Signed::Broken) {
                if (offByLabel) {
                    if (const std::optional<Manifest> manifest = readManifest(readAll(path), &why)) {
                        f.manifest = *manifest;
                        if (!requireDirName || f.manifest.id == label)
                            keepSkipped(std::move(f));
                    }
                    leaveOut(QStringLiteral("it is on `off` in mods.json"));
                } else {
                    leaveOut(QStringLiteral("it is broken: %1").arg(why));
                }
                return;
            }
        }
        const std::optional<Manifest> manifest = readManifest(readAll(path), &why);
        if (!manifest) {
            leaveOut(offByLabel ? QStringLiteral("it is on `off` in mods.json") : QStringLiteral("mod.json: %1").arg(why));
            return;
        }
        f.manifest = *manifest;
        if (requireDirName && f.manifest.id != label) {
            leaveOut(QStringLiteral("its folder isn't named %1, as the mod is").arg(f.manifest.id));
            return;
        }
        if (offByLabel || !isModEnabled(f.manifest, m_settings)) {
            const bool isOff = offByLabel || m_settings.off.contains(f.manifest.id);
            keepSkipped(std::move(f));
            leaveOut(isOff ? QStringLiteral("it is on `off` in mods.json")
                           : QStringLiteral("it is opt-in and not on `on` in mods.json"));
            return;
        }
        if (seenIds.contains(f.manifest.id)) {
            leaveOut(QStringLiteral("a mod with id %1 is already found").arg(f.manifest.id));
            return;
        }
        if (isNewer(f.manifest)) {
            leaveOut(QStringLiteral("it needs version %1.%2 of the API, and this hook has %3.%4").arg(f.manifest.apiMajor).arg(f.manifest.apiMinor).arg(OSM_API_MAJOR).arg(OSM_API_MINOR));
            return;
        }
        seenIds.insert(f.manifest.id);
        all.push_back(std::move(f));
    };

    const QFileInfoList folders = mods.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& folder : folders)
        inspectOne(QDir(folder.absoluteFilePath()), folder.fileName(), false, true);

    // Extra dev folders from mods.json devFolders[] and DRYDOCK_DEV_MODS_DIRS: strictly unsigned / local-only.
    QStringList devPaths = m_settings.devFolders;
    devPaths << devDirsFromEnv();
    QSet<QString> seenDevDirs;
    for (const QString& rawPath : qAsConst(devPaths)) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isDir())
            continue;
        const QString canonical = fi.canonicalFilePath().isEmpty() ? fi.absoluteFilePath() : fi.canonicalFilePath();
        if (seenDevDirs.contains(canonical))
            continue;
        seenDevDirs.insert(canonical);
        const QDir devDir(canonical);
        if (QFile::exists(devDir.filePath(QStringLiteral("mod.json")))) {
            inspectOne(devDir, devDir.dirName(), true, false);
        } else {
            const QFileInfoList children = devDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QFileInfo& child : children)
                inspectOne(QDir(child.absoluteFilePath()), child.fileName(), true, true);
        }
    }

    std::sort(all.begin(), all.end(), [](const Found& a, const Found& b) { return a.manifest.id < b.manifest.id; });
    return all;
}

bool Loader::blockServers(const std::vector<Found>& found)
{
    QStringList names;
    for (const Found& f : found)
        if (f.isSigned != Signed::Yes)
            names << f.manifest.name;
    if (names.isEmpty())
        return true;
    m_servers = std::make_unique<Servers>(m_settings.servers, [names](const QString& host) { showUnsigned(host, names); }, m_log);
    QString why;
    if (!m_servers->block(m_mixins.get(), &why)) {
        m_servers.reset();
        m_log(QStringLiteral("mods that aren't signed are left out, because connections can't be held back: %1").arg(why));
        return false;
    }
    m_log(QStringLiteral("a mod isn't signed, so the game only connects to %1")
              .arg(m_settings.servers.isEmpty() ? QStringLiteral("no server; `servers` in mods.json has none") : m_settings.servers.join(QStringLiteral(", "))));
    return true;
}

bool Loader::load(Running& mod, const QDir& folder, QString* why)
{
    const RuntimeChoice choice = chooseRuntime(mod.manifest);
    if (choice == RuntimeChoice::Wasm) {
        const QString wasmName = mod.manifest.wasmBinary();
        const QString path = folder.absoluteFilePath(wasmName);
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) {
            *why = QStringLiteral("[wasm] missing %1").arg(wasmName);
            return false;
        }
        constexpr qint64 kMaxWasmFileBytes = 64ll * 1024ll * 1024ll;
        if (fi.size() <= 0 || fi.size() > kMaxWasmFileBytes) {
            *why = QStringLiteral("[wasm] %1 size %2 exceeds limit").arg(wasmName).arg(fi.size());
            return false;
        }
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            *why = QStringLiteral("[wasm] can't read %1").arg(wasmName);
            return false;
        }
        const QByteArray bytes = f.readAll();
        bool isGood = false;
        call(mod, [&] {
            QString err;
            mod.wasm = WasmMod::load(bytes, mod.host->table(), &err, &Host::reportWasmOver);
            if (!mod.wasm) {
                *why = QStringLiteral("[wasm] %1").arg(err.isEmpty() ? QStringLiteral("can't load %1").arg(wasmName) : err);
                return;
            }
            mod.since.start();
            if (!mod.wasm->start(&err)) {
                *why = QStringLiteral("[wasm] %1").arg(err.isEmpty() ? QStringLiteral("it can't run, by its own word") : err);
                mod.wasm->abandon();
                mod.wasm.reset();
                return;
            }
            isGood = true;
        });
        if (!isGood) {
            if (mod.wasm)
                mod.wasm->abandon();
            mod.wasm.reset();
            stopModResources(mod.manifest.id);
            if (why->isEmpty())
                *why = QStringLiteral("[wasm] it threw an error at its start");
        }
        return isGood;
    }

    const QString binName = platformBinaryOf(mod.manifest);
    if (binName.isEmpty()) {
        *why = QStringLiteral("no native library for this platform");
        return false;
    }
    const QString path = QDir::toNativeSeparators(folder.absoluteFilePath(binName));
    bool isGood = false;
    call(mod, [&] {
        os::Module library = os::loadModule(path, false);
        if (!library) {
            *why = QStringLiteral("can't load %1").arg(binName);
            return;
        }
        const auto entry = reinterpret_cast<OsmModEntry>(os::symbol(library, "osm_mod_entry"));
        if (!entry) {
            *why = QStringLiteral("%1 has no osm_mod_entry").arg(binName);
            return;
        }
#ifdef _WIN32
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(library);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(library) + dos->e_lfanew);
        m_note.loaded(mod.manifest.id, reinterpret_cast<quintptr>(library), nt->OptionalHeader.SizeOfImage);
#else
        Dl_info info = {};
        if (dladdr(reinterpret_cast<const void*>(entry), &info) && info.dli_fbase) {
            struct SpanCtx {
                quintptr base;
                quintptr lo;
                quintptr hi;
            } span{reinterpret_cast<quintptr>(info.dli_fbase), ~quintptr(0), 0};
            dl_iterate_phdr(
                [](struct dl_phdr_info* ph, size_t, void* data) -> int {
                    auto* c = static_cast<SpanCtx*>(data);
                    if (quintptr(ph->dlpi_addr) != c->base)
                        return 0;
                    for (ElfW(Half) i = 0; i < ph->dlpi_phnum; ++i) {
                        if (ph->dlpi_phdr[i].p_type != PT_LOAD)
                            continue;
                        const quintptr segLo = quintptr(ph->dlpi_addr) + quintptr(ph->dlpi_phdr[i].p_vaddr);
                        const quintptr segHi = segLo + quintptr(ph->dlpi_phdr[i].p_memsz);
                        if (segLo < c->lo) c->lo = segLo;
                        if (segHi > c->hi) c->hi = segHi;
                    }
                    return 1;
                },
                &span);
            if (span.hi > span.lo)
                m_note.loaded(mod.manifest.id, span.lo, span.hi - span.lo);
            else
                m_note.loaded(mod.manifest.id, span.base, 0x100000);
        }
#endif
        mod.calls = {};
        mod.calls.size = sizeof(OsmMod);
        if (!entry(mod.host->table(), &mod.calls)) {
            *why = QStringLiteral("%1 was built with another version of the API than this hook has, %2.%3").arg(binName).arg(OSM_API_MAJOR).arg(OSM_API_MINOR);
            return;
        }
        const OsmMod& c = mod.calls;
        if (!c.start || !c.stop || !c.display_open || !c.display_close || !c.display_draw || !c.event) {
            *why = QStringLiteral("%1 doesn't give all of its functions").arg(binName);
            return;
        }
        if (mod.manifest.uses & UseMixins) {
            const auto native = reinterpret_cast<OsmModNative>(os::symbol(library, "osm_mod_native"));
            if (!native) {
                *why = QStringLiteral("%1 has no osm_mod_native, though \"mixins\" is in uses").arg(binName);
                return;
            }
            native(mod.host->native());
        }
        mod.since.start();
        if (!c.start()) {
            *why = QStringLiteral("it can't run, by its own word");
            return;
        }
        isGood = true;
    });
    if (!isGood && why->isEmpty())
        *why = QStringLiteral("it threw an error at its start");
    return isGood;
}

void Loader::start(const QDir& mods)
{
    m_packs.clear();
    m_packMeta.clear();
    m_skippedMods.clear();
    clearDisplayPacks();
    readFolder();
    std::vector<Found> found = find(mods);
    if (!blockServers(found))
        found.erase(std::remove_if(found.begin(), found.end(), [](const Found& f) { return f.isSigned != Signed::Yes; }), found.end());
    if (found.empty()) {
        m_log(QStringLiteral("no mods run"));
        return;
    }
    m_note.installHandler();

    // Register verified asset packs before starting mods so osm_pack_list/osm_pack_file work during osm_mod_start.
    std::vector<Found> codeMods;
    for (Found& f : found) {
        if (f.manifest.isAssets()) {
            const bool ok = m_packs.registerPack(f.manifest.id, f.manifest.packType, f.folder, f.isSigned == Signed::Yes, f.manifest.files);
            m_log(QStringLiteral("%1: asset pack %2").arg(f.manifest.id, ok ? QStringLiteral("ready") : QStringLiteral("refused (over budget or unsafe file)")));
            if (ok)
                m_packMeta.append(f);
            if (ok && f.manifest.packType == QLatin1String("displays")) {
                DisplayPack dp;
                std::string err;
                if (loadDisplayPack(f.folder.absolutePath().toStdString(), f.manifest.id.toStdString(), dp, err)) {
                    registerDisplayPack(std::move(dp));
                    m_wantsShips = true;
                    m_log(QStringLiteral("%1: display pack ready").arg(f.manifest.id));
                } else {
                    m_log(QStringLiteral("%1: display pack refused: %2").arg(f.manifest.id, QString::fromStdString(err)));
                }
            }
        } else {
            codeMods.push_back(std::move(f));
        }
    }

    for (const Found& f : codeMods) {
        QVector<core::MixinRow> rows;
        for (const Mixin& m : f.manifest.mixins)
            rows.append({m.function, m.fingerprints, m.order, m.alone});
        m_mixins->declare(f.manifest.id, rows);
    }
    for (const Found& f : codeMods) {
        if (chooseRuntime(f.manifest) == RuntimeChoice::None) {
            const bool isMixin = (f.manifest.uses & UseMixins) != 0;
            m_log(QStringLiteral("%1: skipped, %2")
                      .arg(f.manifest.id,
                           isMixin ? QStringLiteral("no native library for this platform")
                                   : QStringLiteral("no WebAssembly or native library for this platform")));
            m_skippedMods.append(f);
            continue;
        }
        m_packs.registerModFolder(f.manifest.id, f.folder, f.isSigned == Signed::Yes, f.manifest.files);
        auto mod = std::make_unique<Running>();
        mod->manifest = f.manifest;
        mod->isSigned = f.isSigned;
        mod->signerLabel = f.signerLabel;
        Host::Needs needs;
        needs.ships = m_ships.get();
        needs.hulls = m_hulls.get();
        needs.mixins = m_mixins.get();
        needs.audio = &m_audio;
        needs.music = &m_music;
        needs.starmap = &m_starmap;
        needs.buildings = &m_buildings;
        needs.lights = &m_lights;
        needs.particles = &m_particles;
        needs.parts = &m_parts;
        needs.viewscreen = &m_viewscreen;
        needs.packs = &m_packs;
        needs.storage = &m_storage;
        needs.worldNav = &m_worldNav;
        needs.serverActors = &m_serverActors;
        needs.actors = &m_actors;
        needs.npcHud = &m_npcHud;
        needs.playerInput = &m_playerInput;
        needs.now = [this] { return double(m_clock.nsecsElapsed()) / 1e9; };
        needs.options = resolveOptionsFor(f.manifest);
        needs.log = m_log;
        mod->host = std::make_unique<Host>(f.manifest, std::move(needs));
        QString why;
        const bool runs = load(*mod, f.folder, &why);
        if (runs) {
            const QString runtimeTag = mod->wasm ? QStringLiteral("[wasm]") : QStringLiteral("[native]");
            m_log(QStringLiteral("%1: runs, version %2, %3 %4")
                      .arg(f.manifest.id, f.manifest.version,
                           f.isSigned == Signed::Yes ? QStringLiteral("signed") : QStringLiteral("not signed"),
                           runtimeTag));
        } else {
            mod->wasm.reset();
            m_mixins->drop(f.manifest.id);
            stopModResources(f.manifest.id);
            mod->isOut = true;
            m_log(QStringLiteral("%1: doesn't run: %2").arg(f.manifest.id, why));
        }
        m_running.push_back(std::move(mod));
    }
    m_mixins->commit();

    ship::Kinds kinds;
    for (const auto& mod : m_running) {
        if (mod->isOut)
            continue;
        if (!mod->manifest.displays.isEmpty() ||
            (mod->manifest.uses & (UseShip | UseShape | UseContacts | UseEvents | UseEffects | UseLights | UseParts | UseCombat | UseView | UseStarmap | UseActors | UseWorld | UseUi | UseStorage)))
            m_wantsShips = true;
        for (const DisplayKind& d : mod->manifest.displays) {
            if (!kinds.contains(d.kind))
                kinds.insert(d.kind, d.hologram);
            else if (Running* owner = modFor(d.kind))
                m_log(QStringLiteral("%1: the display %2 is %3's").arg(mod->manifest.id, d.kind, owner->manifest.id));
            // API 1.2: also register qualified "<tag_id>:<kind>" and non-hyphenated "<id>:<kind>" for #osm1- code-mod routing.
            if (!mod->manifest.tagId.isEmpty())
                kinds.insert(mod->manifest.tagId + QLatin1Char(':') + d.kind, d.hologram);
            if (!mod->manifest.id.contains(QLatin1Char('-')))
                kinds.insert(mod->manifest.id + QLatin1Char(':') + d.kind, d.hologram);
        }
    }
    refreshRuntimeHiddenPrefixes();
    if (m_game.build()) {
        m_designs = std::make_unique<ship::DesignBook>(m_game, kinds);
        m_designsDirty = false;
    }
}

Loader::Running* Loader::modFor(const QString& kind, const QString& tagId) const
{
    const auto declaresKind = [&](const Running& mod) {
        for (const DisplayKind& d : mod.manifest.displays)
            if (d.kind == kind)
                return true;
        return false;
    };

    if (!tagId.isEmpty()) {
        // B3 / E3: displays.json packs take precedence for qualified tags.
        const DisplayDef* def = nullptr;
        if (resolveDisplayPackKind(tagId.toStdString(), kind.toStdString(), def) && def)
            return nullptr;
        // Match code mods by shared tag_id or mod id declaring `kind`.
        for (const auto& mod : m_running) {
            if (mod->isOut)
                continue;
            if ((mod->manifest.tagId == tagId || mod->manifest.id == tagId) && declaresKind(*mod))
                return mod.get();
        }
        return nullptr;
    }

    // Unqualified tag: honor display_owners override before alphabetical mod-id order.
    const QString owner = m_settings.displayOwners.value(kind);
    if (!owner.isEmpty()) {
        for (const auto& mod : m_running) {
            if (!mod->isOut && mod->manifest.id == owner && declaresKind(*mod))
                return mod.get();
        }
    }
    for (const auto& mod : m_running) {
        if (!mod->isOut && declaresKind(*mod))
            return mod.get();
    }
    return nullptr;
}

void Loader::drawn(const DaSc* ship, const double pmv[16])
{
    if (m_isOff || !m_wantsShips || !m_ships || !m_designs || !ship || os::currentThreadId() != m_thread)
        return;
    QString why;
    try {
        draw(ship, pmv);
        return;
    } catch (const std::exception& e) {
        why = QString::fromLocal8Bit(e.what());
    } catch (...) {
        why = QStringLiteral("no word of what");
    }
    m_isOff = true;
    m_log(QStringLiteral("displays are off until the next start, because of an error: %1").arg(why));
}

void Loader::tick()
{
    const double now = nowSec();
    const double dt = m_lastTickSec > 0.0 ? std::max(0.0, now - m_lastTickSec) : 0.0;
    if (m_isOff || (m_lastTickSec > 0.0 && dt < 0.001))
        return;
    m_lastTickSec = now;
    m_audio.tick(now);
    m_music.setDucking(m_audio.isVoiceActive());
    m_music.tick(now);
    if (dt > 0.0)
        m_particles.step(dt);
    if (m_ships)
        forget(m_ships->beginFrame(now));
}

void Loader::draw(const DaSc* ship, const double pmv[16])
{
    tick();
    const double now = nowSec();
    if (m_designsDirty && m_game.build()) {
        m_designs = std::make_unique<ship::DesignBook>(m_game, currentKinds());
        m_designsDirty = false;
    }
    bool isFresh = false;
    const ship::Design& design = m_designs->of(ship, &isFresh);
    if (isFresh)
        for (const ship::RefusedFace& r : design.refused)
            m_log(QStringLiteral("design %1, part %2: \"%3\" shows nothing: %4").arg(design.id).arg(r.part).arg(r.group, r.why));
    const OsmShip handle = m_ships->drawn(ship, design, now, wantsContacts(design));
    if (!handle)
        return;
    m_hulls->drawn(handle, ship, design.id);
    if (m_ships->shipAboard(handle) && std::any_of(m_running.cbegin(), m_running.cend(), [](const auto& mod) { return !mod->isOut && (mod->manifest.uses & UseStarmap); }))
        m_starmap.refreshShip(handle, ship, now);
    const QVector<draw::Shown> all = shown(handle, design, m_ships->takeEvents(), pmv, now);
    if (!all.isEmpty())
        m_painter.drawAll(all, pmv);
    QVector<const draw::Scene*> shipScenes;
    for (const auto& mod : m_running) {
        if (mod->isOut || !(mod->manifest.uses & UseEffects))
            continue;
        if (const draw::Scene* sc = mod->host->shipSceneOf(handle))
            if (!sc->pieces.isEmpty())
                shipScenes.append(sc);
    }
    if (!shipScenes.isEmpty())
        m_painter.drawShipScenes(shipScenes, pmv);
    m_particles.render(handle, pmv);
}

void Loader::shipDraw(OsmShip ship, double now, bool aboard, bool cloakedExternal)
{
    if (m_isOff || !ship || (!aboard && cloakedExternal))
        return;
    for (const auto& mod : m_running) {
        if (mod->isOut || (mod->wasm ? !mod->wasm->hasShipDraw() : !mod->calls.ship_draw) ||
            !(mod->manifest.uses & (UseEffects | UseParts | UseActors | UseWorld | UseUi | UseStorage)))
            continue;
        ShipDrawPace& p = m_shipDrawPace[mod->manifest.id][ship];
        const uint32_t pace = mod->host->shipPaceOf(ship);
        const double period = 1.0 / pace;
        if (p.pace && p.pace != pace)
            p.next = p.drawn + period;
        const bool isFirst = !p.pace;
        p.pace = pace;
        if (!isFirst && now + 0.002 < p.next)
            continue;
        p.next = (isFirst || now - p.next > period) ? now + period : p.next + period;
        p.drawn = now;
        m_parts.beginDraw(mod->manifest.id, ship);
        if (mod->wasm)
            callWasm(*mod, [&](WasmMod& w, QString* e) { return w.shipDraw(ship, double(mod->since.nsecsElapsed()) / 1e9, e); });
        else
            call(*mod, [&] { mod->calls.ship_draw(ship, double(mod->since.nsecsElapsed()) / 1e9); });
    }
}

void Loader::worldTick(double now)
{
    if (m_isOff)
        return;
    (void)now;
    tick();
    for (const auto& mod : m_running) {
        if (mod->isOut || (mod->wasm ? !mod->wasm->hasWorldTick() : !mod->calls.world_tick))
            continue;
        if (!(mod->manifest.uses & (UseEffects | UseActors | UseWorld | UseUi | UseStorage)))
            continue;
        if (mod->wasm)
            callWasm(*mod, [&](WasmMod& w, QString* e) { return w.worldTick(double(mod->since.nsecsElapsed()) / 1e9, e); });
        else
            call(*mod, [&] { mod->calls.world_tick(double(mod->since.nsecsElapsed()) / 1e9); });
    }
}

void Loader::buildingDraw(OsmBuilding building, double now)
{
    if (m_isOff || !building)
        return;
    const bool aboard = m_buildings.aboard(building);
    constexpr double kOffBuildingPeriodSec = 0.25; // 4 Hz when not inside this building
    for (const auto& mod : m_running) {
        if (mod->isOut || (mod->wasm ? !mod->wasm->hasBuildingDraw() : !mod->calls.building_draw))
            continue;
        if (!(mod->manifest.uses & (UseEffects | UseActors | UseWorld | UseUi | UseStorage)))
            continue;
        if (!aboard) {
            auto& byBd = m_buildingDrawNext[mod->manifest.id];
            const auto it = byBd.constFind(building);
            if (it != byBd.constEnd() && now >= it.value() - kOffBuildingPeriodSec && now + 0.002 < it.value())
                continue;
            byBd.insert(building, now + kOffBuildingPeriodSec);
        }
        if (mod->wasm)
            callWasm(*mod, [&](WasmMod& w, QString* e) { return w.buildingDraw(building, double(mod->since.nsecsElapsed()) / 1e9, e); });
        else
            call(*mod, [&] { mod->calls.building_draw(building, double(mod->since.nsecsElapsed()) / 1e9); });
    }
}

void Loader::dispatchUiEvent(const QString& ownerMod, uint32_t kind, uint32_t actorId, uint32_t choice)
{
    if (m_isOff || ownerMod.isEmpty() || (kind != OSM_EVENT_INTERACT && kind != OSM_EVENT_UI_CHOICE))
        return;
    OsmEvent ev = {};
    ev.size = sizeof(ev);
    ev.kind = kind;
    ev.part = actorId;
    ev.contact = actorId;
    ev.value = (kind == OSM_EVENT_UI_CHOICE) ? float(choice) : 0.f;
    for (const auto& mod : m_running) {
        if (mod->isOut || mod->manifest.id != ownerMod)
            continue;
        if (!(mod->manifest.uses & UseUi) || (!mod->wasm && !mod->calls.event))
            return;
        if (mod->wasm)
            callWasm(*mod, [&](WasmMod& w, QString* e) { return w.event(0, &ev, e); });
        else
            call(*mod, [&] { mod->calls.event(0, &ev); });
        return;
    }
}

void Loader::dispatchUiEvent(uint32_t kind, uint32_t actorId, uint32_t choice)
{
    if (m_isOff || (kind != OSM_EVENT_INTERACT && kind != OSM_EVENT_UI_CHOICE))
        return;
    QString ownerMod;
    if (kind == OSM_EVENT_INTERACT) {
        const draw::NpcHud::PromptEntry prompt = m_npcHud.activePrompt();
        if (prompt.actorId == actorId && !prompt.modId.isEmpty())
            ownerMod = prompt.modId;
    } else {
        const draw::NpcHud::CardEntry card = m_npcHud.activeCard();
        if (card.cardId != 0u && card.actorId == actorId && !card.modId.isEmpty())
            ownerMod = card.modId;
    }
    dispatchUiEvent(ownerMod, kind, actorId, choice);
}

QVector<draw::Shown> Loader::shown(OsmShip ship, const ship::Design& design, const QVector<ship::ShipEvent>& events, const double pmv[16], double now)
{
    double eye[3];
    const bool hasEye = draw::eyeOf(pmv, eye);
    openAndClose(ship, design, hasEye ? eye : nullptr);
    giveEvents(events);

    const bool aboard = m_ships ? m_ships->aboard(ship) : true;
    shipDraw(ship, now, aboard, false);

    QVector<draw::Shown> all;
    const auto on = m_open.find(ship);
    if (on == m_open.end())
        return all;
    for (Open& d : on->displays) {
        if (d.packDef) {
            const uint32_t pace = limits::kPace;
            const double period = 1.0 / pace;
            const bool isFirst = !d.pace;
            d.pace = pace;
            if (!isFirst && now + 0.002 < d.next)
                continue;
            d.next = isFirst || now - d.next > period ? now + period : d.next + period;
            d.drawn = now;
            float wFt = 0, hFt = 0;
            d.face.displaySides(&wFt, &hFt);
            const QSize px = draw::panelSize(wFt, hFt);
            OsmShipState st = {};
            st.size = sizeof st;
            if (m_ships)
                m_ships->state(ship, &st);
            const QVector<OsmSystem> sys = m_ships ? m_ships->systems(ship) : QVector<OsmSystem>{};
            QVector<uint32_t> rgba(px.width() * px.height(), 0);
            renderDisplayPackFrame(*d.packDef, d.face.tag.look, d.face.tag.high, st, sys.constData(), sys.size(), rgba.data(), px.width(), px.height());
            draw::Step step;
            step.kind = draw::Step::Pixels;
            step.picture = QImage(reinterpret_cast<const uchar*>(rgba.constData()), px.width(), px.height(), px.width() * 4, QImage::Format_RGBA8888).copy();
            d.packSteps = draw::Steps();
            d.packSteps.steps.append(std::move(step));
            d.packDrawing++;
            continue;
        }
        if (!d.mod || d.mod->isOut)
            continue;
        float at[3];
        if (hasEye)
            draw::eyeAt(d.face, eye, at);
        d.mod->host->seenFrom(d.display, hasEye ? at : nullptr);

        const uint32_t pace = d.mod->host->paceOf(d.display);
        const double period = 1.0 / pace;
        if (d.pace && d.pace != pace)
            d.next = d.drawn + period;
        const bool isFirst = !d.pace;
        d.pace = pace;
        if (!isFirst && now + 0.002 < d.next)
            continue;
        d.next = isFirst || now - d.next > period ? now + period : d.next + period;
        d.drawn = now;
        if (d.mod->wasm)
            callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayDraw(d.display, double(d.mod->since.nsecsElapsed()) / 1e9, e); });
        else
            call(*d.mod, [&] { d.mod->calls.display_draw(d.display, double(d.mod->since.nsecsElapsed()) / 1e9); });
    }
    for (const Open& d : qAsConst(on->displays)) {
        if (d.packDef) {
            if (!d.packDrawing)
                continue;
            draw::Shown s;
            s.display = d.display;
            s.face = &d.face;
            s.hologram = d.hologram;
            s.steps = &d.packSteps;
            s.panelDrawing = d.packDrawing;
            s.hasPartTransform = m_parts.partTransform(ship, d.face.part, s.partTransform);
            all.append(s);
            continue;
        }
        const Drawn* drawn = d.mod->isOut ? nullptr : d.mod->host->drawnOn(d.display);
        if (!drawn)
            continue;
        draw::Shown s;
        s.display = d.display;
        s.face = &d.face;
        s.hologram = d.hologram;
        s.steps = drawn->panelDrawing ? &drawn->steps : nullptr;
        s.scene = drawn->sceneDrawing ? &drawn->scene : nullptr;
        s.panelDrawing = drawn->panelDrawing;
        s.sceneDrawing = drawn->sceneDrawing;
        s.hasPartTransform = m_parts.partTransform(ship, d.face.part, s.partTransform);
        all.append(s);
    }
    return all;
}

void Loader::openAndClose(OsmShip ship, const ship::Design& design, const double* eye)
{
    const auto known = m_open.find(ship);
    if (known != m_open.end() && known->design == design.id && known->parts == design.parts) {
        if (known->hiddenGen != m_hiddenGen) {
            known->hiddenGen = m_hiddenGen;
            m_parts.registerRuntimeHidden(ship, design.runtimeHiddenParts);
        }
        return;
    }
    closeAll(ship);

    m_parts.registerShipParts(ship, design.taggedParts);
    m_parts.registerRuntimeHidden(ship, design.runtimeHiddenParts);
    if (!design.partGeoms.isEmpty()) {
        QHash<uint16_t, draw::PartGeomData> geomMap;
        geomMap.reserve(design.partGeoms.size());
        for (auto it = design.partGeoms.cbegin(); it != design.partGeoms.cend(); ++it)
            geomMap.insert(it.key(), {it->positions, it->normals, it->uvs, it->indices, it->triTexIndices});
        m_parts.registerPartGeometries(ship, geomMap);
    }

    OnShip on;
    on.design = design.id;
    on.parts = design.parts;
    on.hiddenGen = m_hiddenGen;
    for (const ship::Face& face : design.faces) {
        Open d;
        if (!face.tag.pack.isEmpty()) {
            const DisplayDef* def = nullptr;
            if (resolveDisplayPackKind(face.tag.pack.toStdString(), face.tag.kind.toStdString(), def) && def) {
                d.packDef = def;
                d.hologram = isDisplayPackHologram(*def) || face.tag.holo;
                d.face = face;
                on.displays.append(d);
                continue;
            }
            d.mod = modFor(face.tag.kind, face.tag.pack);
            if (!d.mod)
                continue;
        } else {
            d.mod = modFor(face.tag.kind);
            if (!d.mod)
                continue;
        }
        for (const DisplayKind& k : d.mod->manifest.displays)
            if (k.kind == face.tag.kind)
                d.hologram = k.hologram || face.tag.holo;
        d.face = face;
        on.displays.append(d);
    }
    if (eye)
        std::stable_sort(on.displays.begin(), on.displays.end(), [eye](const Open& a, const Open& b) {
            const auto away = [eye](const Open& d) {
                const double x = d.face.toShip[3] - eye[0], y = d.face.toShip[7] - eye[1], z = d.face.toShip[11] - eye[2];
                return x * x + y * y + z * z;
            };
            return away(a) < away(b);
        });
    if (on.displays.size() > limits::kDisplaysAShip) {
        if (!design.id || !m_loggedMany.contains(design.id)) {
            if (design.id)
                m_loggedMany.insert(design.id);
            for (int i = limits::kDisplaysAShip; i < on.displays.size(); ++i)
                m_log(QStringLiteral("design %1, part %2: shows nothing: many").arg(design.id).arg(on.displays[i].face.part));
        }
        on.displays.resize(limits::kDisplaysAShip);
    }

    for (Open& d : on.displays) {
        d.display = ++m_last;
        if (d.packDef)
            continue;
        OsmDisplayInfo info = {};
        info.size = sizeof info;
        info.ship = ship;
        info.at[0] = float(d.face.toShip[3]);
        info.at[1] = float(d.face.toShip[7]);
        info.at[2] = float(d.face.toShip[11]);
        info.raise_ft = float(d.face.tag.raise10) / 10.f;
        info.building = 0;
        info.place[0] = info.at[0];
        info.place[1] = info.at[1];
        info.place[2] = info.at[2];
        info.holo = d.face.tag.holo ? 1u : 0u;
        d.face.displaySides(&info.width_ft, &info.height_ft);
        const QSize px = draw::panelSize(info.width_ft, info.height_ft);
        info.px_w = uint32_t(px.width());
        info.px_h = uint32_t(px.height());
        info.hologram = d.hologram;
        info.look = uint32_t(d.face.tag.look);
        info.high = d.face.tag.high;
        info.scale_100 = uint32_t(d.face.tag.scale100);
        putText(info.kind, d.face.tag.kind);
        putText(info.options, d.face.tag.up ? QStringLiteral("up") : QString());
        const float fwd[3] = {float(d.face.toShip[2]), float(d.face.toShip[6]), float(d.face.toShip[10])};
        d.mod->host->opened(d.display, ship, 0, info.at, fwd);
        if (d.mod->wasm)
            callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayOpen(d.display, &info, e); });
        else
            call(*d.mod, [&] { d.mod->calls.display_open(d.display, &info); });
    }
    m_open.insert(ship, on);
    if (!m_idle.isActive() && m_ships)
        m_idle.start();
}

void Loader::giveEvents(const QVector<ship::ShipEvent>& events)
{
    for (const ship::ShipEvent& e : events) {
        const bool isContact = e.event.kind == OSM_EVENT_CONTACT_NEW || e.event.kind == OSM_EVENT_CONTACT_GONE;
        const bool isCombat = e.event.kind == OSM_EVENT_WEAPONS_FIRED ||
                              e.event.kind == OSM_EVENT_TURRETS_FIRED ||
                              e.event.kind == OSM_EVENT_UNDER_FIRE;
        const bool isUi = e.event.kind == OSM_EVENT_INTERACT || e.event.kind == OSM_EVENT_UI_CHOICE;
        const auto on = m_open.constFind(e.ship);
        for (const auto& mod : m_running) {
            if (mod->isOut || (!mod->wasm && !mod->calls.event))
                continue;
            if (isUi ? !(mod->manifest.uses & UseUi)
                     : (!(mod->manifest.uses & UseEvents) ||
                        (isContact && !(mod->manifest.uses & UseContacts)) ||
                        (isCombat && !(mod->manifest.uses & UseCombat))))
                continue;
            if (!isUi && !mod->manifest.displays.isEmpty() &&
                (on == m_open.constEnd() || std::none_of(on->displays.cbegin(), on->displays.cend(), [&](const Open& d) { return d.mod == mod.get(); })))
                continue;
            if (mod->wasm)
                callWasm(*mod, [&](WasmMod& w, QString* err) { return w.event(e.ship, &e.event, err); });
            else
                call(*mod, [&] { mod->calls.event(e.ship, &e.event); });
        }
    }
}

bool Loader::wantsContacts(const ship::Design& design) const
{
    for (const auto& mod : m_running) {
        if (mod->isOut || !(mod->manifest.uses & UseContacts))
            continue;
        if (mod->manifest.displays.isEmpty())
            return true;
        for (const ship::Face& face : design.faces)
            if (modFor(face.tag.kind, face.tag.pack) == mod.get())
                return true;
    }
    return false;
}

void Loader::buildingDrawn(const void* bd, const double pmv[16], const QVector<QByteArray>& packedParts, bool aboard, uint32_t designId)
{
    if (m_isOff || !bd || !pmv || os::currentThreadId() != m_thread)
        return;
    if (const OsmBuilding building = m_buildings.handleFor(bd))
        m_buildings.setAboard(building, aboard);
    buildingDrawn(bd, nullptr, pmv, packedParts, double(m_clock.nsecsElapsed()) / 1e9, designId);
}

void Loader::buildingDrawn(const void* bd, const float origin[3], const double pmv[16], const QVector<QByteArray>& packedParts, double now, uint32_t designId)
{
    if (m_isOff || !bd || !pmv || os::currentThreadId() != m_thread)
        return;
    const OsmBuilding building = m_buildings.handleFor(bd);
    if (!building)
        return;
    if (origin)
        m_buildings.setOrigin(building, origin);

    buildingDraw(building, now);

    auto known = m_openBuildings.find(building);
    if (known == m_openBuildings.end() || known->design != designId || known->parts != packedParts.size()) {
        closeAllBuilding(building, false);
        ship::Kinds kinds;
        for (const auto& mod : m_running) {
            if (mod->isOut)
                continue;
            for (const DisplayKind& dk : mod->manifest.displays) {
                if (!kinds.contains(dk.kind))
                    kinds.insert(dk.kind, dk.hologram);
                if (!mod->manifest.tagId.isEmpty())
                    kinds.insert(mod->manifest.tagId + QLatin1Char(':') + dk.kind, dk.hologram);
                if (!mod->manifest.id.contains(QLatin1Char('-')))
                    kinds.insert(mod->manifest.id + QLatin1Char(':') + dk.kind, dk.hologram);
            }
        }
        QVector<ship::Face> faces;
        if (!ship::facesInBuilding(packedParts, kinds, &faces))
            return;
        OnShip on;
        on.design = designId;
        on.parts = packedParts.size();
        for (const ship::Face& face : qAsConst(faces)) {
            Open d;
            if (!face.tag.pack.isEmpty()) {
                const DisplayDef* def = nullptr;
                if (resolveDisplayPackKind(face.tag.pack.toStdString(), face.tag.kind.toStdString(), def) && def) {
                    d.packDef = def;
                    d.hologram = isDisplayPackHologram(*def) || face.tag.holo;
                    d.face = face;
                    on.displays.append(d);
                    continue;
                }
                d.mod = modFor(face.tag.kind, face.tag.pack);
                if (!d.mod)
                    continue;
            } else {
                d.mod = modFor(face.tag.kind);
                if (!d.mod)
                    continue;
            }
            for (const DisplayKind& k : d.mod->manifest.displays)
                if (k.kind == face.tag.kind)
                    d.hologram = k.hologram || face.tag.holo;
            d.face = face;
            on.displays.append(d);
        }
        for (Open& d : on.displays) {
            d.display = ++m_last;
            if (d.packDef)
                continue;
            OsmDisplayInfo info = {};
            info.size = sizeof info;
            info.ship = 0;
            info.building = building;
            info.at[0] = float(d.face.toShip[3]);
            info.at[1] = float(d.face.toShip[7]);
            info.at[2] = float(d.face.toShip[11]);
            m_buildings.placeOf(building, d.face, info.place);
            info.raise_ft = float(d.face.tag.raise10) / 10.f;
            info.holo = d.face.tag.holo ? 1u : 0u;
            d.face.displaySides(&info.width_ft, &info.height_ft);
            const QSize px = draw::panelSize(info.width_ft, info.height_ft);
            info.px_w = uint32_t(px.width());
            info.px_h = uint32_t(px.height());
            info.hologram = d.hologram;
            info.look = uint32_t(d.face.tag.look);
            info.high = d.face.tag.high;
            info.scale_100 = uint32_t(d.face.tag.scale100);
            putText(info.kind, d.face.tag.kind);
            putText(info.options, d.face.tag.up ? QStringLiteral("up") : QString());
            const float fwd[3] = {float(d.face.toShip[2]), float(d.face.toShip[6]), float(d.face.toShip[10])};
            d.mod->host->opened(d.display, 0, building, info.place, fwd);
            if (d.mod->wasm)
                callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayOpen(d.display, &info, e); });
            else
                call(*d.mod, [&] { d.mod->calls.display_open(d.display, &info); });
        }
        known = m_openBuildings.insert(building, on);
    }

    QVector<draw::Shown> all;
    double eye[3];
    const bool hasEye = draw::eyeOf(pmv, eye);
    for (Open& d : known->displays) {
        if (d.packDef) {
            const uint32_t pace = limits::kPace;
            const double period = 1.0 / pace;
            const bool isFirst = !d.pace;
            d.pace = pace;
            if (!isFirst && now + 0.002 < d.next)
                continue;
            d.next = isFirst || now - d.next > period ? now + period : d.next + period;
            d.drawn = now;
            float wFt = 0, hFt = 0;
            d.face.displaySides(&wFt, &hFt);
            const QSize px = draw::panelSize(wFt, hFt);
            OsmShipState st = {};
            st.size = sizeof st;
            QVector<uint32_t> rgba(px.width() * px.height(), 0);
            renderDisplayPackFrame(*d.packDef, d.face.tag.look, d.face.tag.high, st, nullptr, 0, rgba.data(), px.width(), px.height());
            draw::Step step;
            step.kind = draw::Step::Pixels;
            step.picture = QImage(reinterpret_cast<const uchar*>(rgba.constData()), px.width(), px.height(), px.width() * 4, QImage::Format_RGBA8888).copy();
            d.packSteps = draw::Steps();
            d.packSteps.steps.append(std::move(step));
            d.packDrawing++;
            continue;
        }
        if (!d.mod || d.mod->isOut)
            continue;
        float at[3];
        if (hasEye)
            draw::eyeAt(d.face, eye, at);
        d.mod->host->seenFrom(d.display, hasEye ? at : nullptr);
        const uint32_t pace = d.mod->host->paceOf(d.display);
        const double period = 1.0 / pace;
        if (d.pace && d.pace != pace)
            d.next = d.drawn + period;
        const bool isFirst = !d.pace;
        d.pace = pace;
        if (!isFirst && now + 0.002 < d.next)
            continue;
        d.next = isFirst || now - d.next > period ? now + period : d.next + period;
        d.drawn = now;
        if (d.mod->wasm)
            callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayDraw(d.display, double(d.mod->since.nsecsElapsed()) / 1e9, e); });
        else
            call(*d.mod, [&] { d.mod->calls.display_draw(d.display, double(d.mod->since.nsecsElapsed()) / 1e9); });
    }
    for (const Open& d : qAsConst(known->displays)) {
        if (d.packDef) {
            if (!d.packDrawing)
                continue;
            draw::Shown s;
            s.display = d.display;
            s.face = &d.face;
            s.hologram = d.hologram;
            s.steps = &d.packSteps;
            s.panelDrawing = d.packDrawing;
            all.append(s);
            continue;
        }
        if (!d.mod || d.mod->isOut)
            continue;
        const Drawn* drawn = d.mod->host->drawnOn(d.display);
        if (!drawn)
            continue;
        draw::Shown s;
        s.display = d.display;
        s.face = &d.face;
        s.hologram = d.hologram;
        s.steps = drawn->panelDrawing ? &drawn->steps : nullptr;
        s.scene = drawn->sceneDrawing ? &drawn->scene : nullptr;
        s.panelDrawing = drawn->panelDrawing;
        s.sceneDrawing = drawn->sceneDrawing;
        all.append(s);
    }
    if (!all.isEmpty())
        m_painter.drawAll(all, pmv);
}

void Loader::closeAllBuilding(OsmBuilding building, bool forgetHandle)
{
    const OnShip on = m_openBuildings.take(building);
    for (const Open& d : on.displays) {
        if (d.mod) {
            if (d.mod->wasm)
                callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayClose(d.display, e); });
            else
                call(*d.mod, [&] { d.mod->calls.display_close(d.display); });
            d.mod->host->closed(d.display);
        }
        m_painter.forget(d.display);
    }
    if (forgetHandle) {
        for (auto it = m_buildingDrawNext.begin(); it != m_buildingDrawNext.end(); ++it)
            it->remove(building);
        m_buildings.forget(building);
    }
}

void Loader::closeAll(OsmShip ship)
{
    const OnShip on = m_open.take(ship);
    for (const Open& d : on.displays) {
        m_viewscreen.forgetDisplay(d.display);
        if (d.mod) {
            if (d.mod->wasm)
                callWasm(*d.mod, [&](WasmMod& w, QString* e) { return w.displayClose(d.display, e); });
            else
                call(*d.mod, [&] { d.mod->calls.display_close(d.display); });
            d.mod->host->closed(d.display);
        }
        m_painter.forget(d.display);
    }
}

void Loader::forget(const QVector<OsmShip>& gone)
{
    for (const OsmShip ship : gone) {
        closeAll(ship);
        if (m_hulls)
            m_hulls->forget(ship);
        m_particles.clear(ship);
        m_lights.forgetShip(ship);
        m_parts.forgetShip(ship);
        m_viewscreen.forgetShip(ship);
        m_worldNav.forgetShip(ship);
        for (const auto& mod : m_running)
            if (mod->host)
                mod->host->forgetFrame(OSM_FRAME_SHIP, ship);
        for (auto it = m_shipDrawPace.begin(); it != m_shipDrawPace.end(); ++it)
            it->remove(ship);
    }
}

void Loader::idle()
{
    if (m_open.isEmpty() || !m_ships || m_isOff) {
        m_idle.stop();
        return;
    }
    forget(m_ships->beginFrame(double(m_clock.nsecsElapsed()) / 1e9));
}

void Loader::stopMod(const QString& modId)
{
    for (auto& mod : m_running) {
        if (mod->manifest.id != modId)
            continue;
        if (!mod->isOut) {
            if (mod->wasm)
                call(*mod, [&] { mod->wasm->stop(); });
            else if (mod->calls.stop)
                call(*mod, [&] { mod->calls.stop(); });
        }
        mod->wasm.reset();
        mod->isOut = true;
        break;
    }
    stopModResources(modId);
    refreshRuntimeHiddenPrefixes();
}

void Loader::stop()
{
    m_idle.stop();
    m_isOff = true;
    m_playerInput.clearBinding();
    m_playerInput.setHooks(nullptr, {});
    m_actors.setFrameContext(nullptr, nullptr);
    m_worldNav.setFrameContext(nullptr, nullptr);
    const QList<OsmShip> ships = m_open.keys();
    for (const OsmShip ship : ships) {
        m_parts.registerRuntimeHidden(ship, {});
        closeAll(ship);
    }
    const QList<OsmBuilding> bds = m_openBuildings.keys();
    for (const OsmBuilding bd : bds)
        closeAllBuilding(bd);
    m_buildingDrawNext.clear();
    m_music.shutdown();
    m_viewscreen.cleanup();
    for (auto mod = m_running.rbegin(); mod != m_running.rend(); ++mod) {
        if (!(*mod)->isOut) {
            if ((*mod)->wasm)
                call(**mod, [&] { (*mod)->wasm->stop(); });
            else if ((*mod)->calls.stop)
                call(**mod, [&] { (*mod)->calls.stop(); });
        }
        (*mod)->wasm.reset();
        stopModResources((*mod)->manifest.id);
        (*mod)->isOut = true;
    }
    m_runtimeHiddenPrefixes.clear();
    ship::setRuntimeHiddenPrefixes({});
    m_designsDirty = false;
    m_storage.flushAll();
    clearDisplayPacks();
}

core::Mixins* Loader::mixins() const
{
    return m_mixins.get();
}

QStringList Loader::running() const
{
    QStringList all;
    for (const auto& mod : m_running)
        if (!mod->isOut)
            all << mod->manifest.id;
    return all;
}

bool Loader::drawsActors() const
{
    return std::any_of(m_running.begin(), m_running.end(), [](const auto& mod) { return !mod->isOut && (mod->manifest.uses & UseActors); });
}

uint32_t Loader::submittedTo(uint32_t frameKind, uint32_t frameHandle) const
{
    uint32_t n = 0;
    for (const auto& mod : m_running)
        if (!mod->isOut && mod->host)
            n += mod->host->submittedTo(frameKind, frameHandle);
    return n;
}

OsmShip Loader::shipHandle(const DaSc* ship) const
{
    return (m_ships && ship) ? m_ships->findHandle(ship) : 0;
}

double Loader::nowSec() const
{
    return double(m_clock.nsecsElapsed()) / 1e9;
}

} // namespace mods
