// SPDX-License-Identifier: MIT
#pragma once

#ifdef DRYDOCK_AS_MOD
#include "osm.h"
#include <cstring>
#endif

#include "exporttarget.h"
#include "gamebinding.h"
#include "gamelocks.h"
#include "guards.h"
#include "hookjob.h"
#include "hullvolume.h"
#include "knownbuilds.h"
#include "libraryjob.h"
#include "request.h"
#include "stacksampler.h"
#include "trashall.h"
#ifdef __linux__
#include "wayland_mouse.h"
#endif

#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLockFile>
#include <QMutex>
#include <QMutexLocker>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QOpenGLWidget>
#include <QPointer>
#include <QSet>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QTimer>

#include <memory>
#ifdef _WIN32
#include <windows.h>
#endif

inline quint32 currentThreadIdU32()
{
#ifdef _WIN32
    return quint32(GetCurrentThreadId());
#else
    return quint32(quintptr(QThread::currentThreadId()));
#endif
}

// The folder the app owns: DRYDOCK_LIBRARY_HOOK_DIR, or %LOCALAPPDATA%/Drydock/library-hook (or XDG_DATA_HOME). Empty if
// neither gives a full path (request.h).
inline QString hookDir()
{
    QString base = qEnvironmentVariable("LOCALAPPDATA");
#ifndef _WIN32
    if (base.isEmpty()) {
        base = qEnvironmentVariable("XDG_DATA_HOME");
        if (base.isEmpty())
            base = QDir::homePath() + QStringLiteral("/.local/share");
    }
#endif
    return hookDirFrom(qEnvironmentVariable("DRYDOCK_LIBRARY_HOOK_DIR"), base);
}

class HookController : public QObject
{
public:
    HookController()
        : m_dir(hookDir()), m_loadedAt(QDateTime::currentDateTimeUtc())
    {
        // No folder: do nothing at all, and write nothing anywhere (not even a log).
        if (m_dir.isEmpty())
            return;
        QDir().mkpath(requestsDir());
        QDir().mkpath(resultsDir());
        // One hooked process per folder. Another one (a second client, or a child process that inherited
        // the plugin variables) logs that and stays idle, so it never takes a request meant for the first.
        m_lock = std::make_unique<QLockFile>(hookLockPath(m_dir));
        if (!claimHookDir(m_lock.get())) {
            log(QStringLiteral("another hooked process (pid %1) already serves this folder; this one (pid %2) stays idle")
                    .arg(holderPid()).arg(QCoreApplication::applicationPid()));
            m_lock.reset();
            m_dir.clear();
            return;
        }
        log(QStringLiteral("plugin loaded (pid %1)").arg(QCoreApplication::applicationPid()));
        // The plugin is created while QGuiApplication is still being constructed; the client's own
        // setup (AuApp) finishes before the event loop runs this.
        QTimer::singleShot(0, this, [this] { init(); });
    }

    ~HookController() override
    {
#ifdef __linux__
        uninstallWaylandMouseLook();
        if (m_waylandController) {
            m_waylandController->shutdown();
            m_waylandController.reset();
        }
#endif
    }

private:
    QString holderPid() const
    {
        qint64 pid = 0;
        QString host, app;
        return m_lock && m_lock->getLockInfo(&pid, &host, &app) ? QString::number(pid) : QStringLiteral("unknown");
    }

    QString requestsDir() const { return QDir(m_dir).filePath(QStringLiteral("requests")); }
    QString resultsDir() const { return QDir(m_dir).filePath(QStringLiteral("results")); }

    void log(const QString& line)
    {
        QMutexLocker lock(&m_logMutex); // the sampler thread logs too
        QFile f(QDir(m_dir).filePath(QStringLiteral("hook.log")));
        if (f.open(QIODevice::Append | QIODevice::Text))
            f.write((QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + QLatin1Char(' ') + line + QLatin1Char('\n')).toUtf8());
    }

    void init()
    {
        if (m_game.init())
            log(QStringLiteral("ready: %1").arg(m_game.buildInfo().value(QStringLiteral("label")).toString()));
        else
            log(QStringLiteral("refused: %1").arg(m_game.refusal()));
        setupGuards();
        writeStatus(QStringLiteral("hook-status"));
        connect(&m_poll, &QTimer::timeout, this, [this] { poll(); });
        m_poll.start(500);
    }

    QJsonObject status() const
    {
        QJsonObject o;
        o[QStringLiteral("op")] = QStringLiteral("status");
        o[QStringLiteral("ready")] = m_game.ready();
        o[QStringLiteral("build")] = m_game.buildInfo();
        o[QStringLiteral("options")] = m_options.toJson();
        o[QStringLiteral("guards")] = QJsonObject{{m_flora.name, m_flora.toJson()},
                                                  {m_buildingScan.name, m_buildingScan.toJson()},
                                                  {m_memoryLog.name, m_memoryLog.toJson()},
                                                  {m_cloudNoise.name, m_cloudNoise.toJson()},
                                                  {m_shafts.name, m_shafts.toJson()},
                                                  {m_streaks.name, m_streaks.toJson()},
                                                  {m_halo.name, m_halo.toJson()},
                                                  {m_wisps.name, m_wisps.toJson()},
                                                  {m_nebula.name, m_nebula.toJson()},
                                                  {m_keepOnline.name, m_keepOnline.toJson()},
                                                  {m_trashAll.name, m_trashAll.toJson()},
                                                  {m_autosave.name, m_autosave.toJson()},
                                                  {m_sampler.name, m_sampler.toJson()},
                                                  {m_hullVolume.name, m_hullVolume.toJson()},
                                                  {m_palette.name, m_palette.toJson()},
                                                  {m_cloakPanel.name, m_cloakPanel.toJson()},
                                                  {m_waylandMouse.name, m_waylandMouse.toJson()}};
        // paletteFullSizeLive: set in options.json, active (its rule is in the gates), and what it has done.
        o[QStringLiteral("paletteFullSizeLive")] =
            QJsonObject{{QStringLiteral("set"), m_options.paletteFullSizeLive},
                        {QStringLiteral("active"), palette::liveSwitchSet()},
                        {QStringLiteral("why"), m_liveWhy},
                        {QStringLiteral("limit"), kRepoMaxImageDimension},
                        {QStringLiteral("clientLimit"), 256},
                        {QStringLiteral("runs"), int(*palette::liveCappedCounter())},
                        {QStringLiteral("imagesScaled"), int(*palette::liveScaledCounter())}};
        if (!m_game.ready()) {
            o[QStringLiteral("refusal")] = m_game.refusal();
            return o;
        }
        o[QStringLiteral("runMode")] = m_game.runMode();
        QWidget* v = m_game.view();
        o[QStringLiteral("inGame")] = v != nullptr;
        if (v) {
            const bool inDesigner = m_game.isInDesignEnvironment(v);
            o[QStringLiteral("inDesigner")] = inDesigner;
            o[QStringLiteral("designMode")] = m_game.designMode(v);
        }
        o[QStringLiteral("busy")] = m_job != nullptr;
        return o;
    }

    void writeStatus(const QString& id, const QString& waiting = QString())
    {
        QJsonObject o = status();
        if (!waiting.isEmpty())
            o[QStringLiteral("waiting")] = waiting; // other requests wait for this; status never does
        o[QStringLiteral("id")] = id;
        o[QStringLiteral("ok")] = true;
        writeResult(id, o);
    }

    void writeResult(const QString& id, const QJsonObject& o)
    {
        QString err;
        if (!writeJsonAtomically(QDir(resultsDir()).filePath(id + QStringLiteral(".json")), o, &err))
            log(QStringLiteral("%1: couldn't write the result: %2").arg(id, err));
    }

    void poll()
    {
        reportGuardFires();
        // A request written before this client started was left waiting while it was closed: never run it
        // (request.h). Checked on every poll, so one copied in later with an old date is caught too.
        for (const QString& id : expireStaleRequests(requestsDir(), m_loadedAt)) {
            log(QStringLiteral("%1: written before the client started; marked expired, not run").arg(id));
            writeResult(id, expiredResult(id));
        }
        // The shallowest loop the poll has run in is the client's main loop.
        const int loopLevel = QThread::currentThread()->loopLevel();
        m_startLoopLevel = qMin(m_startLoopLevel, loopLevel);
        // Why other requests wait now: a running job, a game dialog, or a game call's own event loop
        // (lifetimes.h). Status requests never wait; they answer at once and say so.
        QString busy;
        if (m_job)
            busy = QStringLiteral("a library request is running");
        else if (requestsWait(QApplication::activeModalWidget() != nullptr, loopLevel, m_startLoopLevel))
            busy = QStringLiteral("the game has a dialog open or is in the middle of a step");
        QDir req(requestsDir());
        const QFileInfoList files = req.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Time | QDir::Reversed);
        // Every status request is answered now, whatever is queued ahead of it; then the oldest other request
        // runs if nothing makes requests wait (lifetimes.h, planRequests). A stale-dated file is left for the
        // next poll's expiry pass.
        QVector<bool> isStatus, stale;
        for (const QFileInfo& fi : files) {
            stale.append(requestIsStale(fi.lastModified(), m_loadedAt));
            isStatus.append(!stale.last() && isStatusRequest(fi));
        }
        const RequestPlan plan = planRequests(isStatus, stale, !busy.isEmpty());
        for (int i : plan.answerNow)
            claimAndRun(req, files[i], busy);
        if (plan.waiting) {
            if (!m_waitLogged)
                log(QStringLiteral("a request is waiting: %1").arg(busy));
            m_waitLogged = true;
            return;
        }
        m_waitLogged = false;
        if (plan.run >= 0)
            claimAndRun(req, files[plan.run], busy); // one job at a time
    }

    // Whether the request file asks for status (read without claiming it; a file still being written isn't).
    static bool isStatusRequest(const QFileInfo& fi)
    {
        QFile f(fi.filePath());
        if (!f.open(QIODevice::ReadOnly))
            return false;
        HookRequest r;
        QString err;
        return parseRequest(fi.completeBaseName(), f.read(1 << 20), &r, &err) && r.op == HookRequest::Status;
    }

    void claimAndRun(const QDir& req, const QFileInfo& fi, const QString& busy)
    {
        const QString id = fi.completeBaseName();
        const QString taken = req.filePath(id + QStringLiteral(".taken"));
        QFile::remove(taken);
        if (!QFile::rename(fi.filePath(), taken))
            return; // still being written, or someone else has it
        QFile f(taken);
        QByteArray body;
        if (f.open(QIODevice::ReadOnly))
            body = f.read(1 << 20);
        f.close();

        HookRequest r;
        QString err;
        if (!isValidRequestId(id)) {
            log(QStringLiteral("ignored a request with a bad file name"));
            return;
        }
        log(QStringLiteral("%1: request %2").arg(id, QString::fromUtf8(body).simplified()));
        if (!parseRequest(id, body, &r, &err)) {
            QJsonObject o{{QStringLiteral("id"), id}, {QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
            writeResult(id, o);
            return;
        }
        if (r.op == HookRequest::Status) {
            writeStatus(id, busy);
            return;
        }
        if (!busy.isEmpty())
            return; // not reached: a busy poll claims status requests only
        if (!m_game.ready()) {
            QJsonObject o{{QStringLiteral("id"), id}, {QStringLiteral("ok"), false},
                          {QStringLiteral("error"), QStringLiteral("The hook refused this client: %1").arg(m_game.refusal())}};
            writeResult(id, o);
            return;
        }
        if (r.op == HookRequest::Finalize) {
            auto* job = new HookJob(m_game, r, resultsDir(), [this](const QString& s) { log(s); },
                                    [this](HookJob* j) { jobDone(j, j->result()); });
            m_job = job;
            job->start();
        } else {
            auto* job = new LibraryJob(m_game, m_librarySession, r, resultsDir(), [this](const QString& s) { log(s); },
                                       [this](LibraryJob* j) { jobDone(j, j->result()); });
            m_job = job;
            job->start();
        }
    }

    void jobDone(QObject* j, const QJsonObject& result)
    {
        writeResult(result.value(QStringLiteral("id")).toString(), result);
        j->deleteLater();
        m_job = nullptr;
    }

    // --- round 4: crash guards, the single-player designer kept online, Trash All, autosave ---

    QString optionsPath() const { return QDir(m_dir).filePath(QStringLiteral("options.json")); }

    template <class Fn>
    bool safely(const QString& what, Fn&& fn)
    {
        try {
            fn();
            return true;
        } catch (const std::exception& e) {
            log(QStringLiteral("%1: the game threw an error: %2").arg(what, QString::fromLocal8Bit(e.what())));
        } catch (...) {
            log(QStringLiteral("%1: the game threw an error").arg(what));
        }
        return false;
    }

    void setupGuards()
    {
        QString note;
        m_options = loadOptions(optionsPath(), &note);
        if (!note.isEmpty())
            log(QStringLiteral("options: %1").arg(note));
#ifdef DRYDOCK_AS_MOD
        if (osm_host) {
            auto readOptBool = [](const char* id, bool* dst) {
                char buf[16] = {};
                if (osm_option(id, buf, sizeof buf)) {
                    if (std::strcmp(buf, "on") == 0)
                        *dst = true;
                    else if (std::strcmp(buf, "off") == 0)
                        *dst = false;
                }
            };
            readOptBool("flora-guard", &m_options.floraGuard);
            readOptBool("trash-all", &m_options.trashAll);
            readOptBool("hull-volume-fix", &m_options.hullVolumeFix);
            readOptBool("offline-palette-full-size", &m_options.offlinePaletteFullSize);
            readOptBool("palette-full-size-live", &m_options.paletteFullSizeLive);
            readOptBool("building-scan-fix", &m_options.buildingScanFix);
            readOptBool("cloak-panel-fix", &m_options.cloakPanelFix);
            readOptBool("keep-designer-online", &m_options.keepDesignerOnline);
            readOptBool("late-nebula", &m_options.lateNebula);
            {
                char buf[16] = {};
                if (osm_option("exp-graphics-fixes", buf, sizeof buf)) {
                    const bool on = std::strcmp(buf, "on") == 0;
                    m_options.skipCloudNoise = on;
                    m_options.smoothStarShafts = on;
                    m_options.steadyStarHalo = on;
                    m_options.steadyDustWisps = on;
                }
            }
            readOptBool("memory-log-hitch", &m_options.memoryLogHitch);
            readOptBool("autosave-focus-loss", &m_options.autosaveOnFocusLoss);
            readOptBool("long-frame-sampler", &m_options.longFrameSampler);
            readOptBool("wayland-mouse-look", &m_options.waylandMouseLook);
        }
#endif
        m_flora.name = QStringLiteral("floraGuard");
        m_buildingScan.name = QStringLiteral("buildingScanFix");
        m_buildingScan.enabled = m_options.buildingScanFix;
        m_memoryLog.name = QStringLiteral("memoryLogHitch");
        m_hullVolume.name = QStringLiteral("hullVolumeFix");
        m_hullVolume.enabled = m_options.hullVolumeFix;
        m_palette.name = QStringLiteral("offlinePaletteFullSize");
        m_palette.enabled = m_options.offlinePaletteFullSize;
        m_memoryLog.enabled = m_options.memoryLogHitch;
        m_cloudNoise.name = QStringLiteral("skipCloudNoise");
        m_cloudNoise.enabled = m_options.skipCloudNoise;
        m_shafts.name = QStringLiteral("smoothStarShafts");
        m_shafts.enabled = m_options.smoothStarShafts;
        m_halo.name = QStringLiteral("steadyStarHalo");
        m_halo.enabled = m_options.steadyStarHalo;
        m_streaks.name = QStringLiteral("starStreakPercent");
        m_streaks.enabled = m_options.starStreakPercent != 100;
        m_wisps.name = QStringLiteral("steadyDustWisps");
        m_wisps.enabled = m_options.steadyDustWisps;
        m_nebula.name = QStringLiteral("lateNebula");
        m_nebula.enabled = m_options.lateNebula;
        m_keepOnline.name = QStringLiteral("keepDesignerOnline");
        m_cloakPanel.name = QStringLiteral("cloakPanelFix");
        m_trashAll.name = QStringLiteral("trashAll");
        m_autosave.name = QStringLiteral("autosaveOnFocusLoss");
        m_sampler.name = QStringLiteral("longFrameSampler");
        m_waylandMouse.name = QStringLiteral("waylandMouseLook");
        m_flora.enabled = m_options.floraGuard;
        m_keepOnline.enabled = m_options.keepDesignerOnline;
        m_cloakPanel.enabled = m_options.cloakPanelFix;
        m_trashAll.enabled = m_options.trashAll;
        m_autosave.enabled = m_options.autosaveOnFocusLoss;
        m_sampler.enabled = m_options.longFrameSampler;
        m_waylandMouse.enabled = m_options.waylandMouseLook;
        const QString off = QStringLiteral("switched off in options.json");

        // The flora guard: the null-VAO teardown crash (guards.h).
        if (!m_flora.enabled) {
            m_flora.why = off;
        } else {
            quintptr start = 0;
            int size = 0;
            QString why;
            if (!m_game.floraGuardTarget(&start, &size, &why))
                m_flora.why = why;
            else
                installNullVaoGuard(start, size, 2, &m_flora);
        }
        logGuard(m_flora);

        // The building scan fix: BuildingChanged's 20 m ring spacing (guards.h).
        if (!m_buildingScan.enabled) {
            m_buildingScan.why = off;
            log(QStringLiteral("buildingScanFix: off (%1)").arg(m_buildingScan.why));
        } else {
            int size = 0;
            const KnownBuild* b = m_game.build();
            if (!b)
                m_buildingScan.why = QStringLiteral("unknown client build");
            else if (m_game.buildingScanTarget(b->buildingScan.funcRva, &size, &m_buildingScan.why))
                installBuildingScanFix(m_game.moduleBase(), b->buildingScan, size, &m_buildingScan);
            if (m_buildingScan.installed)
                log(m_buildingScan.why.isEmpty()
                        ? QStringLiteral("buildingScanFix: on (BuildingChanged scans at 20 m spacing, as its comment says)")
                        : QStringLiteral("buildingScanFix: on, with a note (%1)").arg(m_buildingScan.why));
            else
                log(QStringLiteral("buildingScanFix: refused (%1); the client's code is unchanged").arg(m_buildingScan.why));
        }

        // The memory log line's thread count, taken off the render thread (guards.h).
        if (!m_memoryLog.enabled) {
            m_memoryLog.why = off;
            log(QStringLiteral("memoryLogHitch: off (%1)").arg(m_memoryLog.why));
        } else {
            int size = 0;
            const KnownBuild* b = m_game.build();
            if (!b)
                m_memoryLog.why = QStringLiteral("unknown client build");
            else if (m_game.memoryLogTarget(b->memoryLog.logLineRva, b->memoryLog.threadCountRva, &size,
                                            &m_memoryLog.why))
                installMemoryLogFix(m_game.moduleBase(), b->memoryLog, size, threadCountCode(b->memoryLog),
                                    &m_memoryLog);
            if (m_memoryLog.installed) {
                m_memoryLog.fired = threadcount::callCounter();
                log(m_memoryLog.why.isEmpty()
                        ? QStringLiteral("memoryLogHitch: on (the memory line's thread count is taken on a pool thread; "
                                         "the line is only written while Render Counters is on)")
                        : QStringLiteral("memoryLogHitch: on, with a note (%1)").arg(m_memoryLog.why));
            } else {
                log(QStringLiteral("memoryLogHitch: refused (%1); the client's code is unchanged").arg(m_memoryLog.why));
            }
        }

        // Refresh Obstructions and Finalize: the hull volume counted fast, the same count (hullvolume.h).
        if (!m_hullVolume.enabled) {
            m_hullVolume.why = off;
            log(QStringLiteral("hullVolumeFix: off (%1)").arg(m_hullVolume.why));
        } else {
            const KnownBuild* b = m_game.build();
            int sizes[kHullHashedFunctions] = {};
            if (!b)
                m_hullVolume.why = QStringLiteral("unknown client build");
            else if (m_game.hullVolumeTargets(b->hullVolume, sizes, &m_hullVolume.why))
                installHullVolumeFix(m_game.moduleBase(), b->hullVolume, sizes,
                                     hullUnwindInfo(m_game.moduleBase(), b->hullVolume.voxelsRva,
                                                    b->hullVolume.loopRva),
                                     &m_hullVolume);
            if (m_hullVolume.installed)
                log(m_hullVolume.why.isEmpty()
                        ? QStringLiteral("hullVolumeFix: on (Refresh Obstructions and Finalize count the hull volume "
                                         "without the per-point work; the count is the same)")
                        : QStringLiteral("hullVolumeFix: on, with a note (%1)").arg(m_hullVolume.why));
            else
                log(QStringLiteral("hullVolumeFix: refused (%1); the client's code is unchanged").arg(m_hullVolume.why));
        }

        // Single player: palette images kept at full size (guards.h). Online the game's repair always runs, unless
        // a listed server or paletteFullSizeLive says otherwise.
        // paletteFullSizeLive: its state, every start.
        if (m_options.paletteFullSizeLive)
            log(QStringLiteral("paletteFullSizeLive: on: online, the client's 256 px palette limit is replaced by the "
                               "repo's 2048 px limit"));
        else
            log(QStringLiteral("paletteFullSizeLive: off (%1); online the client's 256 px palette limit applies, "
                               "except on a listed server").arg(off));
        // The gates go in for either switch; offlinePaletteFullSize off only stops the single-player skip.
        if (!m_palette.enabled && !m_options.paletteFullSizeLive) {
            m_palette.why = off;
            log(QStringLiteral("offlinePaletteFullSize: off (%1); single player scales palette images over 256 px "
                               "as online does").arg(m_palette.why));
        } else {
            const KnownBuild* b = m_game.build();
            int sizes[kPaletteSizes] = {};
            QByteArray text;
            quint32 textRva = 0;
            QVector<QByteArray> data;
            const volatile int* runState = nullptr;
            if (!b)
                m_palette.why = QStringLiteral("unknown client build");
            else if (m_game.resolvePaletteLayout(b->paletteRepair, &m_paletteLayout, &m_palette.why) &&
                     m_game.paletteTargets(m_paletteLayout, sizes, &text, &textRva, &data, &runState, &m_palette.why))
                installPaletteGate(m_game.moduleBase(), m_paletteLayout, sizes, text, textRva, data, runState,
                                   &m_palette);
            palette::setSinglePlayerKeep(m_options.offlinePaletteFullSize);
            const bool live = m_options.paletteFullSizeLive;
            if (!m_palette.installed && live) {
                m_liveWhy = QStringLiteral("the palette gates aren't in: %1").arg(m_palette.why);
                log(QStringLiteral("paletteFullSizeLive: refused (%1); online the client's 256 px limit applies")
                        .arg(m_liveWhy));
            }
            if (m_palette.installed && (!m_options.paletteFullSizeServers.isEmpty() || live)) {
                // Online on our own servers too (guards.h). Public or non-IPv4 entries are dropped here.
                QStringList notes;
                const QVector<quint32> servers = parsePaletteServers(m_options.paletteFullSizeServers, &notes);
                for (const QString& n : notes)
                    log(QStringLiteral("offlinePaletteFullSize: %1").arg(n));
                QString why;
                const QObject* socket = m_game.sceneSocket(m_paletteLayout, &why);
                // paletteFullSizeLive: on any server, with the palette's layout pinned (guards.h).
                const PaletteRepairLayout* cap = nullptr;
                if (live) {
                    QString capWhy;
                    if (!socket)
                        m_liveWhy = why;
                    else if (!paletteCapPinned(text, textRva, m_paletteLayout, &capWhy))
                        m_liveWhy = capWhy;
                    else
                        cap = &m_paletteLayout;
                    if (!cap)
                        log(QStringLiteral("paletteFullSizeLive: refused (%1); online the client's 256 px limit "
                                           "applies").arg(m_liveWhy));
                }
                if (!m_options.paletteFullSizeServers.isEmpty() && (servers.isEmpty() || !socket))
                    log(QStringLiteral("paletteFullSizeServers: off (%1); online the game's repair runs on our "
                                       "own servers too")
                            .arg(servers.isEmpty() ? QStringLiteral("no private IPv4 address listed") : why));
                if (socket && (!servers.isEmpty() || cap)) {
                    palette::setServerMode(servers, socket, currentThreadIdU32(), cap);
                    if (!servers.isEmpty()) {
                        QStringList names;
                        for (quint32 a : servers)
                            names.append(ipv4Text(a));
                        log(QStringLiteral("paletteFullSizeServers: on for %1 (online, only while the client is "
                                           "connected there and nowhere else)").arg(names.join(QStringLiteral(", "))));
                    }
                    if (cap)
                        log(QStringLiteral("paletteFullSizeLive: active; on every server (only while the client's "
                                           "one remote is that server), palette images over 2048 px are scaled to "
                                           "fit 2048 and smaller ones keep their size"));
                    m_serverModeWatched = true;
                }
            }
            if (m_palette.installed && !m_options.offlinePaletteFullSize)
                log(QStringLiteral("offlinePaletteFullSize: off (%1); single player scales palette images over 256 px "
                                   "as the client does (the gates are in for paletteFullSizeLive only)").arg(off));
            else if (m_palette.installed)
                log(m_palette.why.isEmpty()
                        ? QStringLiteral("offlinePaletteFullSize: on (in single player, palette images over 256 px keep "
                                         "their size on load and at finalize; online the game scales them as usual)")
                        : QStringLiteral("offlinePaletteFullSize: on, with a note (%1)").arg(m_palette.why));
            else if (m_options.offlinePaletteFullSize)
                log(QStringLiteral("offlinePaletteFullSize: refused (%1); the client's code is unchanged").arg(m_palette.why));
        }

        // The volumetric cloud noise, built when a pass first reads it (guards.h).
        if (!m_cloudNoise.enabled) {
            m_cloudNoise.why = off;
            log(QStringLiteral("skipCloudNoise: off (%1)").arg(m_cloudNoise.why));
        } else {
            const KnownBuild* b = m_game.build();
            int sizes[6] = {};
            if (!b)
                m_cloudNoise.why = QStringLiteral("unknown client build");
            else if (m_game.cloudNoiseTargets(b->cloudNoise.readyRva, b->cloudNoise.createNoiseRva,
                                              b->cloudNoise.createBlueRva, b->cloudNoise.setCommonRva,
                                              b->cloudNoise.nebulaRva, b->cloudNoise.wormholeRva, sizes,
                                              &m_cloudNoise.why))
                installCloudNoiseSkip(m_game.moduleBase(), b->cloudNoise, sizes, openGl32Functions(), &m_cloudNoise);
            if (m_cloudNoise.installed)
                log(m_cloudNoise.why.isEmpty()
                        ? QStringLiteral("skipCloudNoise: on (the volumetric cloud noise is built when a pass first "
                                         "reads it, not at setup)")
                        : QStringLiteral("skipCloudNoise: on, with a note (%1)").arg(m_cloudNoise.why));
            else
                log(QStringLiteral("skipCloudNoise: refused (%1); the client's code is unchanged").arg(m_cloudNoise.why));
        }

        // The -exp graphics' star light shafts without the grain, and the plus round bright stars (guards.h). Both
        // shaders load in the same call, so one patch serves the two.
        {
            GuardState site;
            const KnownBuild* b = m_game.build();
            int size = 0;
            if (!b)
                site.why = QStringLiteral("unknown client build");
            else if ((m_shafts.enabled || m_streaks.enabled || m_halo.enabled) && m_game.shaftTarget(b->shafts, &size, &site.why)) {
                ShaftLayout sl = b->shafts;
#ifdef __linux__
                if (sl.readyRva == 0) {
                    sl.readyRva = m_game.symbols().rva("_ZN9AuExpPost5ReadyEv");
                    sl.holdRva = m_game.symbols().rva("_Z16AuGLSLHoldSourceb");
                    sl.sourcesRva = m_game.symbols().rva("s_GLSLProgramSrc");
                }
#endif
                installShaftSmoothing(m_game.moduleBase(), sl, size,
                                      {m_options.smoothStarShafts, m_options.starShaftPercent, m_options.starStreakPercent,
                                       m_options.starCrossPercent, m_options.steadyStarHalo,
                                       m_options.starShaftSoftness},
                                      &site);
            }
            auto settle = [&](GuardState& g, volatile long* fired, const QString& offWhy, const QString& on) {
                if (!g.enabled) {
                    g.why = offWhy;
                    log(QStringLiteral("%1: off (%2)").arg(g.name, offWhy));
                    return;
                }
                g.installed = site.installed;
                g.why = site.why;
                if (!g.installed) {
                    log(QStringLiteral("%1: refused (%2); the client's code is unchanged").arg(g.name, g.why));
                    return;
                }
                g.fired = fired;
                log(g.why.isEmpty() ? QStringLiteral("%1: on at %2").arg(g.name, on)
                                    : QStringLiteral("%1: on, with a note (%2)").arg(g.name, g.why));
            };
            settle(m_shafts, shafts::smoothedCounter(), off,
                   QStringLiteral("%1%, star cross at %2% (changes the shaft shader when the -exp graphics load)")
                       .arg(m_options.starShaftPercent).arg(m_options.starCrossPercent));
            settle(m_halo, shafts::haloCounter(), off,
                   QStringLiteral("load (changes three bloom shaders when the -exp graphics load)"));
            settle(m_streaks, shafts::streakCounter(), QStringLiteral("100%, the game's own"),
                   QStringLiteral("%1% (changes the bloom shader when the -exp graphics load)").arg(m_options.starStreakPercent));
        }

        // The -exp space dust's wisps, cut by the far clip plane (guards.h).
        if (!m_wisps.enabled) {
            m_wisps.why = off;
            log(QStringLiteral("steadyDustWisps: off (%1)").arg(m_wisps.why));
        } else {
            const KnownBuild* b = m_game.build();
            int size = 0;
            if (!b)
                m_wisps.why = QStringLiteral("unknown client build");
            else if (m_game.wispTarget(b->wisps, b->shafts, &size, &m_wisps.why)) {
                ShaftLayout sl = b->shafts;
                WispLayout wl = b->wisps;
#ifdef __linux__
                if (sl.holdRva == 0) {
                    sl.holdRva = m_game.symbols().rva("_Z16AuGLSLHoldSourceb");
                    sl.sourcesRva = m_game.symbols().rva("s_GLSLProgramSrc");
                }
                if (wl.drawRva == 0)
                    wl.drawRva = m_game.symbols().rva("_ZN14AuExpParticles4DrawER11AuGLEffectsRK11AuMatrix4x4S4_ijby");
#endif
                installWispFix(m_game.moduleBase(), wl, sl, size, &m_wisps);
            }
            if (m_wisps.installed) {
                m_wisps.fired = wisps::steadiedCounter();
                log(m_wisps.why.isEmpty()
                        ? QStringLiteral("steadyDustWisps: on (changes the wisp shader when the -exp space dust loads)")
                        : QStringLiteral("steadyDustWisps: on, with a note (%1)").arg(m_wisps.why));
            } else {
                log(QStringLiteral("steadyDustWisps: refused (%1); the client's code is unchanged").arg(m_wisps.why));
            }
        }

        // The nebula that missed the sky (guards.h). Nothing is written until a sky turns out to lack one.
        if (!m_nebula.enabled) {
            m_nebula.why = off;
        } else if (m_game.checkLateNebula(&m_nebula.why)) {
            m_nebula.installed = true;
            connect(&m_nebulaTimer, &QTimer::timeout, this, [this] { lateNebulaTick(); });
            m_nebulaTimer.start(kLateNebulaIntervalMs);
        }
        logGuard(m_nebula);

        // Single player: keep the avatar online while the client is in the background in a designer, and block
        // DaPerson::Tock's automatic DesignEnvironmentExit so load-in races and long foreground freezes (Finalize)
        // never eject the player onto the homeworld ("forbidden forest").
        if (!m_keepOnline.enabled) {
            m_keepOnline.why = off;
        } else if (m_game.checkKeepOnline(&m_keepOnline.why)) {
            m_keepOnline.installed = true;
            m_keepOnline.fired = &m_keepOnlineCount;
            connect(&m_keepTimer, &QTimer::timeout, this, [this] { keepOnlineTick(); });
            m_keepTimer.start(kKeepOnlineIntervalMs);
            DesignerExitTarget target;
            const volatile int* runState = nullptr;
            if (m_game.designerExitTarget(&target, &runState, &m_keepOnlineExitGate.why))
                installDesignerExitGate(m_game.moduleBase(), target, runState, &m_keepOnlineExitGate);
            m_keepOnline.details = [] {
                return QJsonObject{{QStringLiteral("ejectionGateInstalled"), designerExit::live()},
                                   {QStringLiteral("ejectionBlocked"), int(*designerExit::blockedCounter())}};
            };
            if (!m_keepOnlineExitGate.installed)
                m_keepOnline.why = QStringLiteral("background timer active; Tock ejection gate refused (%1)")
                                       .arg(m_keepOnlineExitGate.why);
            else if (!m_keepOnlineExitGate.why.isEmpty())
                m_keepOnline.why = QStringLiteral("Tock ejection gate active (%1)").arg(m_keepOnlineExitGate.why);
            else
                m_keepOnline.why = QStringLiteral("keeps the avatar online in the background, and blocks single-player "
                                                  "timeout ejection in DaPerson::Tock");
        }
        logGuard(m_keepOnline);

        // Shield Station cloak indicator fix: keep cloak state on DaVessel copy-construction (guards.h).
        if (!m_cloakPanel.enabled) {
            m_cloakPanel.why = off;
            log(QStringLiteral("cloakPanelFix: off (%1)").arg(m_cloakPanel.why));
        } else {
            CloakPanelTarget target;
            if (m_game.cloakPanelTarget(&target, &m_cloakPanel.why))
                installCloakPanelFix(m_game.moduleBase(), target, &m_cloakPanel);
            if (m_cloakPanel.installed)
                log(m_cloakPanel.why.isEmpty()
                        ? QStringLiteral("cloakPanelFix: on (DaVessel clones keep cloak state so the Shield Station "
                                         "panel updates)")
                        : QStringLiteral("cloakPanelFix: on, with a note (%1)").arg(m_cloakPanel.why));
            else
                log(QStringLiteral("cloakPanelFix: refused (%1); the client's code is unchanged").arg(m_cloakPanel.why));
        }

        // Trash All: watch for building windows being shown.
        if (!m_trashAll.enabled) {
            m_trashAll.why = off;
        } else if (m_game.checkTrashAll(&m_trashAll.why)) {
            m_trashAll.installed = true;
            m_trashAll.fired = &m_trashCount;
            TrashAllAccess a;
            a.fullCount = [this](QWidget* w) { return m_game.buildingSelectedCount(w); };
            a.amountBox = [this](QWidget* w) { return m_game.buildingAmountBox(w); };
            a.trashButton = [this](QWidget* w) -> QPushButton* {
                QSpinBox* spin = m_game.buildingAmountBox(w);
                // The window's row is Amount label, amount box, Take Items, Trash Items (aubldbuilding.cpp:128-132).
                return spin ? TrashAll::buttonAfter(w, spin, 2) : nullptr;
            };
            a.itemName = [](QWidget* w) { return TrashAll::selectedListText(w); };
            a.pressTrash = [this](QWidget* w) {
                const bool sent = TrashAll::invokeSlot(w, "TrashPressed");
                if (sent)
                    ++m_trashCount;
                return sent;
            };
            a.confirm = [](QWidget* w, const QString& q) { return TrashAll::askCancelDefault(w, q); };
            a.inform = [](QWidget* w, const QString& t) { QMessageBox::information(w, QStringLiteral("Trash All"), t); };
            a.log = [this](const QString& line) { log(line); };
            m_trash = std::make_unique<TrashAll>(a);
            qApp->installEventFilter(this);
        }
        logGuard(m_trashAll);

        // Autosave of the studio's design when the client loses focus: an option, off unless switched on.
        if (!m_autosave.enabled) {
            m_autosave.why = QStringLiteral("off (switch it on in options.json)");
        } else if (!m_game.ready()) {
            m_autosave.why = QStringLiteral("needs the hook's library binding, which refused this client");
        } else {
            m_autosave.installed = true;
            m_autosave.fired = &m_autosaveCount;
            connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
                if (st != Qt::ApplicationActive)
                    autosave();
            });
        }
        logGuard(m_autosave);

        // The long-frame sampler: an option, off unless switched on, and only on a build the hook knows.
        setupSampler();
        logGuard(m_sampler);

        // Native Wayland mouse-look (guards.h, wayland_mouse.h).
        if (!m_waylandMouse.enabled) {
            m_waylandMouse.why = off;
        } else {
#ifndef __linux__
            m_waylandMouse.why = QStringLiteral("Linux Wayland only");
#else
            const KnownBuild* b = m_game.build();
            if (!b || b->waylandMouse.rawIsActiveRva == 0) {
                m_waylandMouse.why = QStringLiteral("no Wayland mouse-look layout for this build");
            } else if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland"), Qt::CaseInsensitive)) {
                m_waylandMouse.why = QStringLiteral("platform is '%1', not Wayland").arg(QGuiApplication::platformName());
            } else {
                m_waylandController = std::make_unique<wayland_mouse::Controller>(
                    [this](const QString& line) { log(line); });
                if (!m_waylandController->init()) {
                    m_waylandMouse.why = QStringLiteral("Wayland pointer-lock protocols unavailable (see log)");
                    m_waylandController.reset();
                } else {
                    installWaylandMouseLook(m_game.moduleBase(), b->waylandMouse, m_waylandController.get(),
                                            &m_waylandMouse);
                    if (!m_waylandMouse.installed) {
                        m_waylandController->shutdown();
                        m_waylandController.reset();
                    }
                }
            }
#endif
        }
        logGuard(m_waylandMouse);
    }

    // stacksampler.h. The render thread is this one: init() runs on the GUI thread.
    void setupSampler()
    {
        if (!m_sampler.enabled) {
            m_sampler.why = QStringLiteral("off (switch it on in options.json)");
            return;
        }
        if (!m_game.knownBuild()) {
            m_sampler.why = QStringLiteral("unknown client build");
            return;
        }
        perf::SamplerConfig cfg;
        cfg.dir = QDir(m_dir).filePath(QStringLiteral("perf"));
        cfg.header = QStringLiteral("client %1, pid %2")
                         .arg(m_game.buildInfo().value(QStringLiteral("label")).toString())
                         .arg(QCoreApplication::applicationPid());
        cfg.threadId = currentThreadIdU32();
        cfg.exeSymbols = &m_game.symbols();
        cfg.exeBase = quint64(m_game.moduleBase());
        cfg.thresholdMs = m_options.longFrameMs;
        cfg.log = [this](const QString& line) { log(line); };
        QString why;
        if (!m_longFrames.start(cfg, &why)) {
            m_sampler.why = why;
            return;
        }
        m_sampler.installed = true;
        m_sampler.fired = m_longFrames.episodeCounter();
        m_longFrames.setActive(QGuiApplication::applicationState() == Qt::ApplicationActive);
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState st) { m_longFrames.setActive(st == Qt::ApplicationActive); });
        connect(qGuiApp, &QCoreApplication::aboutToQuit, this, [this] { m_longFrames.stop(); });
        // The client's 3D view is a QOpenGLWidget; each frame it swaps is a frame boundary. Views come and go
        // (the designer, the scene): a new one is picked up as soon as it is shown (eventFilter), and the
        // scan every couple of seconds is the fallback for any that slip past.
        qApp->installEventFilter(this);
        connect(&m_viewTimer, &QTimer::timeout, this, [this] { watchViews(); });
        m_viewTimer.start(2000);
        watchViews();
        log(QStringLiteral("longFrameSampler: log %1").arg(QDir::toNativeSeparators(m_longFrames.logPath())));
    }

    void watchViews()
    {
        if (!m_loggedView && ++m_viewScans == 15)
            log(QStringLiteral("longFrameSampler: no 3D view (QOpenGLWidget) yet after 30 s; still looking. "
                               "Nothing is sampled until one swaps a frame"));
        for (QWidget* w : QApplication::allWidgets())
            if (auto* gl = qobject_cast<QOpenGLWidget*>(w))
                attachView(gl);
    }

    static bool isSamplerView(const QOpenGLWidget* gl)
    {
        return gl && (gl->inherits("AuDesignerView") || isSamplerViewClass(gl->metaObject()->className()));
    }

    void attachView(QOpenGLWidget* gl)
    {
        if (!isSamplerView(gl) || m_watchedViews.contains(gl))
            return;
        m_watchedViews.insert(gl);
        connect(gl, &QOpenGLWidget::frameSwapped, this, [this] { m_longFrames.noteFrame(); });
        connect(gl, &QObject::destroyed, this, [this](QObject* o) { m_watchedViews.remove(o); });
        if (!m_loggedView) {
            m_loggedView = true;
            log(QStringLiteral("longFrameSampler: watching the client's 3D view (%1)")
                    .arg(QString::fromLatin1(gl->metaObject()->className())));
        }
    }

    void logGuard(const GuardState& g)
    {
        if (g.installed && !g.why.isEmpty())
            log(QStringLiteral("%1: on, with a note (%2)").arg(g.name, g.why));
        else if (g.installed)
            log(QStringLiteral("%1: on").arg(g.name));
        else
            log(QStringLiteral("%1: not on (%2)").arg(g.name, g.why));
    }

    void reportGuardFires()
    {
        reportHullVolume();
        reportShafts();
        reportStreaks();
        reportHalo();
        reportWisps();
        if (m_flora.installed && m_flora.fired && *m_flora.fired != m_flora.reported) {
            const long n = *m_flora.fired;
            log(QStringLiteral("floraGuard: skipped %1 flora VAO(s) that were never created, during the planet's GL "
                               "teardown (%2 in this session); without the guard the client would have crashed")
                    .arg(n - m_flora.reported).arg(n));
            m_flora.reported = n;
        }
        if (m_keepOnlineExitGate.installed && *designerExit::blockedCounter() != m_keepOnlineBlockedReported) {
            const long n = *designerExit::blockedCounter();
            log(QStringLiteral("keepDesignerOnline: blocked single-player designer ejection in DaPerson::Tock "
                               "(%1 in this session)").arg(n));
            m_keepOnlineBlockedReported = n;
        }
        if (m_palette.installed && *palette::skippedCounter() != m_palette.reported) {
            const long n = *palette::skippedCounter();
            log(QStringLiteral("offlinePaletteFullSize: single player, so the game's palette repair was skipped; "
                               "images keep their size (%1 in this session)").arg(n));
            m_palette.reported = n;
        }
        if (m_serverModeWatched && ++m_serverModeTick % 10 == 0) { // every 5 s: say when the server mode starts or stops
            QString why;
            palette::Mode mode = palette::Mode::Game;
            const bool on = palette::serverModeNow(&why, &mode);
            const QString server = ipv4Text(palette::lastServer());
            const QString state = !on ? why
                                      : (mode == palette::Mode::Cap ? QStringLiteral("cap ") : QStringLiteral("keep ")) +
                                            server;
            if (state != m_serverModeState) {
                const QString who = palette::liveSwitchSet() ? QStringLiteral("paletteFullSizeLive")
                                                             : QStringLiteral("paletteFullSizeServers");
                if (on && mode == palette::Mode::Cap)
                    log(QStringLiteral("paletteFullSizeLive: connected to %1; the switch is active there: the "
                                       "client's 256 px limit is replaced by the repo's 2048 px limit").arg(server));
                else if (on)
                    log(QStringLiteral("paletteFullSizeServers: connected to the listed server %1; palette images keep "
                                       "their size").arg(server));
                else
                    log(QStringLiteral("%1: not active (%2); the client's 256 px repair runs").arg(who, why));
                m_serverModeState = state;
            }
        }
        if (m_palette.installed && *palette::serverSkippedCounter() != m_paletteServerReported) {
            const long n = *palette::serverSkippedCounter();
            log(QStringLiteral("paletteFullSizeServers: on the listed server %1, so the game's palette repair was "
                               "skipped (%2 in this session)").arg(ipv4Text(palette::lastServer())).arg(n));
            m_paletteServerReported = n;
        }
        if (m_palette.installed && *palette::liveCappedCounter() != m_paletteLiveReported) {
            const long n = *palette::liveCappedCounter();
            log(QStringLiteral("paletteFullSizeLive: on %1, the repo's 2048 px rule ran in place of the client's "
                               "256 px repair (%2 in this session; %3 image(s) over 2048 px scaled to fit so far)")
                    .arg(ipv4Text(palette::lastServer())).arg(n).arg(*palette::liveScaledCounter()));
            m_paletteLiveReported = n;
        }
        if (m_palette.installed && *palette::slotSkippedCounter() != m_paletteSlotReported) {
            const long n = *palette::slotSkippedCounter();
            log(QStringLiteral("offlinePaletteFullSize: single player, so the palette dialog's shrink was skipped; "
                               "images keep their size (%1 in this session)").arg(n));
            m_paletteSlotReported = n;
        }
        if (m_cloudNoise.installed && *cloudnoise::skippedCounter() != m_cloudNoise.reported) {
            const long n = *cloudnoise::skippedCounter();
            log(QStringLiteral("skipCloudNoise: the volumetric setup ran and left the cloud noise until a pass needs "
                               "it (%1 in this session)").arg(n));
            m_cloudNoise.reported = n;
        }
        if (m_cloudNoise.installed && *cloudnoise::builtCounter() != m_cloudNoiseBuiltReported) {
            const long n = *cloudnoise::builtCounter();
            log(QStringLiteral("skipCloudNoise: a volumetric pass (clouds, nebula fog or wormhole) read the cloud noise; "
                               "built it then (%1 in this session)").arg(n));
            m_cloudNoiseBuiltReported = n;
        }
    }

    // One line per finished hull volume count (the poll runs after it, or while the progress dialog pumps
    // events, when the counts before it have finished). Several between two polls: the last one, and how many.
    void reportHullVolume()
    {
        if (!m_hullVolume.installed)
            return;
        const long passed = *hullvolume::passedCounter();
        if (passed != m_hullPassedReported) {
            // Also covers a loop handed back outside the hook's own counts (another caller of HullVolumeVoxels).
            m_hullPassedReported = passed;
            log(QStringLiteral("hullVolumeFix: %1 hull loop(s) handed back to the client's own slow loop in this "
                               "session (the last because %2)")
                    .arg(passed).arg(hullvolume::statusDetails().value(QStringLiteral("handedBackWhy")).toString()));
        }
        if (*hullvolume::doneCounter() == m_hullVolume.reported)
            return;
        const long done = *hullvolume::doneCounter();
        const long since = done - m_hullVolume.reported;
        m_hullVolume.reported = done;
        const hullvolume::LastRun r = hullvolume::lastRun();
        QString line = r.canceled
                           ? QStringLiteral("hullVolumeFix: a hull volume count was canceled")
                           : QStringLiteral("hullVolumeFix: counted a hull volume of %1 m3 (%2 m3 from the points)")
                                 .arg(r.result).arg(r.voxels);
        line += QStringLiteral("; %1 hull loop(s) the fast way").arg(r.hulls);
        if (r.passed)
            line += QStringLiteral(", %1 handed back to the client's own slow loop (because %2; the count is the same)")
                        .arg(r.passed).arg(hullvolume::passReasonText(r.passReason));
        line += QStringLiteral(" (%1 count(s) in this session").arg(done);
        if (since > 1)
            line += QStringLiteral(", %1 since the last line").arg(since);
        line += QLatin1Char(')');
        log(line);
    }

    void reportStreaks()
    {
        if (!m_streaks.installed)
            return;
        if (*shafts::streakCounter() != m_streaks.reported) {
            m_streaks.reported = *shafts::streakCounter();
            log(QStringLiteral("starStreakPercent: the game loaded the changed bloom shader (%1 in this session)")
                    .arg(m_streaks.reported));
        }
        if (*shafts::streakLeftCounter() != m_streaksLeftReported) {
            m_streaksLeftReported = *shafts::streakLeftCounter();
            log(QStringLiteral("starStreakPercent: left the game's own bloom shader (%1)").arg(shafts::streakLeftWhy()));
        }
    }

    void reportHalo()
    {
        if (!m_halo.installed)
            return;
        if (*shafts::haloCounter() != m_halo.reported) {
            m_halo.reported = *shafts::haloCounter();
            log(QStringLiteral("steadyStarHalo: the game loaded the steadier bloom (%1 shaders in this session, 3 each time)")
                    .arg(m_halo.reported));
        }
        if (*shafts::haloLeftCounter() != m_haloLeftReported) {
            m_haloLeftReported = *shafts::haloLeftCounter();
            log(QStringLiteral("steadyStarHalo: left a bloom shader as the game has it (%1)").arg(shafts::haloLeftWhy()));
        }
    }

    void reportWisps()
    {
        if (!m_wisps.installed)
            return;
        if (*wisps::steadiedCounter() != m_wisps.reported) {
            m_wisps.reported = *wisps::steadiedCounter();
            log(QStringLiteral("steadyDustWisps: the game loaded the steady wisp shader (%1 in this session)")
                    .arg(m_wisps.reported));
        }
        if (*wisps::leftCounter() != m_wispsLeftReported) {
            m_wispsLeftReported = *wisps::leftCounter();
            log(QStringLiteral("steadyDustWisps: left the game's own wisp shader (%1)").arg(wisps::leftWhy()));
        }
    }

    void reportShafts()
    {
        if (!m_shafts.installed)
            return;
        if (*shafts::smoothedCounter() != m_shafts.reported) {
            m_shafts.reported = *shafts::smoothedCounter();
            log(QStringLiteral("smoothStarShafts: the game loaded the smoother shaft shader (%1 in this session)")
                    .arg(m_shafts.reported));
        }
        if (*shafts::leftCounter() != m_shaftsLeftReported) {
            m_shaftsLeftReported = *shafts::leftCounter();
            log(QStringLiteral("smoothStarShafts: left the game's own shaft shader (%1)").arg(shafts::leftWhy()));
        }
    }

    void lateNebulaTick()
    {
        QWidget* v = m_game.view();
        if (!v)
            return;
        GameBinding::Nebula r = GameBinding::Nebula::NoSky;
        quintptr sector = 0;
        const bool mark = m_nebulaTries < kLateNebulaTries;
        if (!safely(QStringLiteral("lateNebula"), [&] { r = m_game.lateNebula(v, mark, &sector); })) {
            m_nebulaTimer.stop();
            log(QStringLiteral("lateNebula: stopped for this session"));
            return;
        }
        if (sector && sector != m_nebulaSector) {
            m_nebulaSector = sector;
            m_nebulaTries = 0;
            m_nebulaSaid = -1;
        }
        // One line each time the answer changes, so the log shows what the hook found in this sector.
        if (int(r) != m_nebulaSaid) {
            m_nebulaSaid = int(r);
            if (r == GameBinding::Nebula::NoSky)
                log(QStringLiteral("lateNebula: no sky to look at yet (no avatar, or it isn't in a sector)"));
            else if (r == GameBinding::Nebula::HasOne)
                log(QStringLiteral("lateNebula: this sector's sky has its nebula"));
            else if (r == GameBinding::Nebula::None)
                log(QStringLiteral("lateNebula: this sector's sky isn't meant to have a nebula"));
            else if (r == GameBinding::Nebula::NotArrived)
                log(QStringLiteral("lateNebula: the sky was built without a nebula, and the sector that could hold one "
                                   "isn't here yet; watching for it"));
        }
        if (r == GameBinding::Nebula::Marked && mark) {
            ++m_nebulaTries;
            log(QStringLiteral("lateNebula: the sector with the nebula is here; asked the game to rebuild the sky (%1 of %2)")
                    .arg(m_nebulaTries).arg(kLateNebulaTries));
        }
    }

    void keepOnlineTick()
    {
        const bool active = QGuiApplication::applicationState() == Qt::ApplicationActive;
        if (!shouldKeepOnline(m_game.runMode(), active, true)) {
            if (m_keepStretch > 0)
                log(QStringLiteral("keepDesignerOnline: the client is back; kept the avatar online %1 time(s) while "
                                   "it was in the background").arg(m_keepStretch));
            m_keepStretch = 0;
            return;
        }
        GameBinding::KeepOnline r = GameBinding::KeepOnline::NoAvatar;
        if (!safely(QStringLiteral("keepDesignerOnline"), [&] { r = m_game.refreshAvatarOnlineInDesigner(); }))
            return;
        if (r != GameBinding::KeepOnline::Refreshed)
            return;
        ++m_keepOnlineCount;
        if (m_keepStretch++ == 0)
            log(QStringLiteral("keepDesignerOnline: single player, client in the background, avatar in a designer: "
                               "keeping it online every %1 s, so the game doesn't take it out of the designer")
                    .arg(kKeepOnlineIntervalMs / 1000));
    }

    void autosave()
    {
        if (m_job || !m_game.ready())
            return;
        if (m_lastAutosave.isValid() && m_lastAutosave.elapsed() < 60000)
            return; // at most once a minute
        QWidget* v = m_game.view();
        if (!v || !m_game.isInDesignEnvironment(v))
            return;
        const QString dir = QDir(m_dir).filePath(QStringLiteral("autosave"));
        QDir().mkpath(dir);
        bool ran = false;
        safely(QStringLiteral("autosaveOnFocusLoss"), [&] {
            QString name;
            gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* d, game::DaPerson*) {
                if (d)
                    name = m_game.designName(d);
            });
            const QString path = QDir(dir).filePath(autosaveFileName(name, QDateTime::currentDateTime()));
            bool wrote = false;
            QString err;
            // File|Save's writer, as library-export uses it (libraryjob.cpp): scene lock, DaDesigner::SaveToFile.
            writeNewFile(path, [&](const QString& temp) {
                gamelocks::withSceneLocked(m_game, v, [&](game::DaPerson* person) {
                    if (!person)
                        return;
                    game::DaDesigner* studio = m_game.parentDesigner(person);
                    if (!studio)
                        return;
                    wrote = m_game.studioSaveToFile(studio, m_game.avatarOf(person).id, temp, nullptr);
                });
                return wrote;
            }, &err);
            ran = true;
            if (wrote) {
                ++m_autosaveCount;
                m_lastAutosave.start();
                const int pruned = pruneAutosaves(dir, kAutosaveKeep);
                log(QStringLiteral("autosaveOnFocusLoss: saved the studio's design to %1%2").arg(path)
                        .arg(pruned ? QStringLiteral(" (removed %1 older)").arg(pruned) : QString()));
            } else {
                log(QStringLiteral("autosaveOnFocusLoss: not saved (%1)")
                        .arg(err.isEmpty() ? QStringLiteral("the game's writer returned false") : err));
            }
        });
        Q_UNUSED(ran);
    }

    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (m_sampler.installed && (e->type() == QEvent::Show || e->type() == QEvent::Polish) && o->isWidgetType()) {
            if (auto* gl = qobject_cast<QOpenGLWidget*>(static_cast<QWidget*>(o)))
                attachView(gl);
        }
        if (e->type() == QEvent::Show && m_trash && o->isWidgetType() && m_game.isBuildingWindow(o)) {
            auto* w = static_cast<QWidget*>(o);
            if (m_trash->attach(w))
                log(QStringLiteral("trashAll: added the button to a building window"));
        }
        return QObject::eventFilter(o, e);
    }

    HookOptions m_options;
    GuardState m_flora, m_buildingScan, m_memoryLog, m_cloudNoise, m_shafts, m_streaks, m_halo, m_wisps, m_nebula, m_keepOnline, m_cloakPanel, m_trashAll, m_autosave, m_sampler, m_hullVolume, m_palette, m_waylandMouse;
#ifdef __linux__
    std::unique_ptr<wayland_mouse::Controller> m_waylandController;
#endif
    PaletteRepairLayout m_paletteLayout{};
    long m_cloudNoiseBuiltReported = 0;
    long m_hullPassedReported = 0;
    long m_shaftsLeftReported = 0;
    long m_streaksLeftReported = 0;
    long m_haloLeftReported = 0;
    long m_wispsLeftReported = 0;
    QTimer m_nebulaTimer;
    quintptr m_nebulaSector = 0; // the sector the next two are about
    int m_nebulaTries = 0;
    int m_nebulaSaid = -1;
    perf::LongFrameSampler m_longFrames;
    QMutex m_logMutex;
    QTimer m_viewTimer;
    QSet<QObject*> m_watchedViews;
    bool m_loggedView = false;
    int m_viewScans = 0;
    long m_keepOnlineCount = 0, m_keepOnlineBlockedReported = 0, m_trashCount = 0, m_autosaveCount = 0;
    GuardState m_keepOnlineExitGate;
    int m_keepStretch = 0;
    QTimer m_keepTimer;
    QElapsedTimer m_lastAutosave;
    std::unique_ptr<TrashAll> m_trash;

    QString m_dir;
    QDateTime m_loadedAt; // when the plugin loaded; older request files are expired, not run
    std::unique_ptr<QLockFile> m_lock;
    GameBinding m_game;
    QTimer m_poll;
    long m_paletteSlotReported = 0;
    long m_paletteServerReported = 0;
    long m_paletteLiveReported = 0;
    QString m_liveWhy; // why paletteFullSizeLive isn't active, when it's set
    bool m_serverModeWatched = false;
    int m_serverModeTick = 0;
    QString m_serverModeState;
    int m_startLoopLevel = 1 << 30; // the shallowest event loop the poll has run in: the client's main loop
    bool m_waitLogged = false;
    QObject* m_job = nullptr; // a HookJob or a LibraryJob
    // What the library requests have asked the server for in this client session (libraryrefresh.h):
    // one Refresh Blueprints at most on its own, more only when a request says "refresh".
    LibrarySession m_librarySession;
};

