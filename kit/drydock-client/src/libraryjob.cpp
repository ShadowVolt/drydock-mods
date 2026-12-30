// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE).
// Source citations are under the game source's src/lib unless they name app/; where the shipped 2.0.7
// client differs, the shipped client is followed and the difference is noted.
#include "libraryjob.h"

#include "confirmdialog.h"
#include "dialogwatch.h"
#include "exporttarget.h"
#include "gamelocks.h"
#include "librarylist.h"
#include "librarytext.h"
#include "lifetimes.h"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QMetaObject>
#include <QMutexLocker>
#include <QTimer>

#include <exception>

namespace {

constexpr int kPollMs = 250;
constexpr int kSettleMs = 500; // after the studio shows the design, before it is written (a choice)
constexpr int kReplyWaitMs = 20000;   // how long to wait for the server's in-game answer to a media save (a choice)

const char* opName(HookRequest::Op op)
{
    switch (op) {
    case HookRequest::Library:
        return "library";
    case HookRequest::MediaSave:
        return "media-save";
    case HookRequest::LibraryExport:
        return "library-export";
    default:
        return "?";
    }
}

} // namespace

LibraryJob::LibraryJob(const GameBinding& game, LibrarySession& session, const HookRequest& req,
                       const QString& resultsDir, std::function<void(const QString&)> log,
                       std::function<void(LibraryJob*)> done)
    : m_game(game), m_session(session), m_req(req), m_resultsDir(resultsDir), m_log(std::move(log)), m_done(std::move(done))
{
    m_result[QStringLiteral("id")] = req.id;
    m_result[QStringLiteral("op")] = QLatin1String(opName(req.op));
    m_result[QStringLiteral("cancelled")] = false;
    if (req.op == HookRequest::LibraryExport)
        m_result[QStringLiteral("file")] = req.file;
}

void LibraryJob::guarded(const std::function<void()>& step, const QString& whatFailed)
{
    if (m_finished)
        return;
    try {
        step();
    } catch (const std::exception& e) {
        finish(QStringLiteral("%1 The game threw an error: %2").arg(whatFailed, QString::fromLocal8Bit(e.what())));
    } catch (...) {
        finish(QStringLiteral("%1 The game threw an error.").arg(whatFailed));
    }
}

void LibraryJob::start()
{
    guarded([this] {
        m_result[QStringLiteral("runMode")] = m_game.runMode();
        m_view = m_game.view();
        m_frame = m_game.frame();
        if (!m_view || !m_frame)
            return finish(QStringLiteral("The game isn't showing the world or the designer yet."));

        if (m_req.op == HookRequest::Library) {
            // Read only, so it runs anywhere; the studio state only picks the words for a list that didn't come
            // (librarytext.h).
            m_inStudio = m_game.isInDesignEnvironment(m_view);
            m_result[QStringLiteral("inDesigner")] = m_inStudio;
            return withList([this] { listLibrary(); });
        }

        // Both of these change something (media in your gear, or the studio's open design), so they run only
        // where the stock menus run them, and only with no other window up. "In a studio" is a Design
        // Studio or a ship's designer terminal: both are a DaDesigner to the client (librarytext.h).
        if (QApplication::activeModalWidget())
            return finish(QStringLiteral("A game window is open. Close it and try again."));
        m_inStudio = m_game.isInDesignEnvironment(m_view);
        m_result[QStringLiteral("inDesigner")] = m_inStudio;
        if (m_req.op == HookRequest::MediaSave) {
            m_result[QStringLiteral("outsideStudio")] = m_req.outsideStudio;
            if (!m_inStudio && !m_req.outsideStudio)
                return finish(libraryText::studioOnlyMedia());
            return withList([this] { mediaSave(); });
        }
        if (!m_inStudio)
            return finish(libraryText::studioOnlyOpen());
        // Before anything is sent: the stock Open replaces the studio's design, so a target that can't be
        // written must stop the job here, not after the round trip.
        const QString problem = newFileProblem(m_req.file);
        if (!problem.isEmpty())
            return finish(problem);
        withList([this] { exportOpen(); });
    }, QStringLiteral("Nothing was done."));
}

void LibraryJob::withList(std::function<void()> next)
{
    m_result[QStringLiteral("refreshAsked")] = m_req.refresh;
    m_gate = std::make_unique<LibraryListGate>(
        m_session, qApp, "ScLibraryUpdated()",
        [this] {
            QMutexLocker lock(m_game.libraryListMutex());
            return !m_game.libraryList()->isEmpty();
        },
        [this] {
            m_log(QStringLiteral("%1: library list requested (Refresh Blueprints, once in this action)").arg(m_req.id));
            m_game.requestLibraryList();
        },
        [this, next](const LibraryListGate::Outcome& o) {
            m_result[QStringLiteral("libraryRequests")] = o.sent ? 1 : 0;
            m_result[QStringLiteral("sessionLibraryRequests")] = m_session.requestsSent;
            m_result[QStringLiteral("oneMoreAllowed")] = o.oneMoreAllowed;
            if (o.sent && !o.answered)
                return finish(libraryText::listNotArrived(m_policy.waitMs / 1000, m_inStudio, o.oneMoreAllowed));
            if (!o.sent && !o.listHasEntries)
                return finish(libraryText::listEmptyNothingSent());
            m_filledByClient = o.answeredInCall;
            m_sentThisJob = o.sent;
            m_oneMore = o.oneMoreAllowed;
            // Only the single-player client's own list is known to be whole (libraryrefresh.h).
            m_result[QStringLiteral("mayBeIncomplete")] = !m_filledByClient;
            m_log(o.sent ? QStringLiteral("%1: library list arrived").arg(m_req.id)
                         : QStringLiteral("%1: reading the client's list; nothing sent").arg(m_req.id));
            QTimer::singleShot(0, this, [this, next] { guarded(next, QStringLiteral("Nothing more was done.")); });
        },
        m_policy);
    if (!m_gate->start(m_req.refresh))
        finish(QStringLiteral("This client has no ScLibraryUpdated signal to wait for. Nothing was sent."));
}

// --- library: the list, read only ---

void LibraryJob::listLibrary()
{
    auto readList = [this] {
        m_items = librarylist::readAll(m_game, m_game.libraryListMutex(), *m_game.libraryList());
        return librarylist::fingerprint(m_items);
    };
    if (m_filledByClient) {
        // Filled in full on this thread before the request call returned: nothing else writes it meanwhile.
        readList();
        m_settled = true;
        return answerLibrary();
    }
    // A server's list: read it until two reads a moment apart agree (an answer may still be refilling it).
    // Local reads only; nothing is sent.
    m_settler = std::make_unique<ListSettler>(
        qApp, "ScLibraryUpdated()", readList,
        [this](bool settled, int reads) {
            m_result[QStringLiteral("listReads")] = reads;
            QTimer::singleShot(0, this, [this, settled] {
                guarded([this, settled] {
                    m_settled = settled;
                    answerLibrary();
                }, QStringLiteral("Nothing more was done."));
            });
        });
    if (!m_settler->start())
        finish(QStringLiteral("This client has no ScLibraryUpdated signal to wait for."));
}

void LibraryJob::answerLibrary()
{
    const ListVerdict v = judgeLibraryList(m_filledByClient, m_settled, m_items.size(), m_oneMore);
    m_result[QStringLiteral("mayBeIncomplete")] = v.mayBeIncomplete;
    // "earlier": nothing was sent, so this is the client's list as an earlier refresh (the hook's or the
    // player's) left it.
    m_result[QStringLiteral("listSource")] = m_filledByClient ? QStringLiteral("client")
                                             : m_sentThisJob  ? QStringLiteral("server")
                                                              : QStringLiteral("earlier");
    if (!v.ok) {
        m_result[QStringLiteral("count")] = m_items.size();
        return finish(v.error);
    }
    QJsonArray designs;
    for (const librarylist::Item& i : qAsConst(m_items)) {
        QString thumbFile;
        if (!i.thumbnail.isNull()) {
            thumbFile = QStringLiteral("%1-%2.png").arg(m_req.id).arg(i.id);
            if (!i.thumbnail.save(QDir(m_resultsDir).filePath(thumbFile), "PNG"))
                thumbFile.clear();
        }
        designs.append(librarylist::toJson(i, thumbFile));
    }
    m_result[QStringLiteral("count")] = designs.size();
    m_result[QStringLiteral("designs")] = designs;
    finish();
}

// --- media-save: DesignerGearSaveSc with one more question before the save ---

void LibraryJob::mediaSave()
{
    QWidget* v = m_view;
    QWidget* fr = m_frame;
    if (!v || !fr)
        return finish(QStringLiteral("The game isn't showing the world or the designer any more. Nothing was sent."));
    if (m_game.isInDesignEnvironment(v) != m_inStudio)
        return finish(m_inStudio ? libraryText::leftStudio() + QStringLiteral(" Nothing was sent.")
                                 : QStringLiteral("You entered a studio meanwhile. Nothing was sent; ask again there."));
    if (QApplication::activeModalWidget())
        return finish(QStringLiteral("A game window opened. Nothing was sent."));
    // Shipped client: DesignerGearSaveSc first lets the old-ship panel finish (OldShipAskToFinish). It runs
    // that only in a studio (it returns before, elsewhere), so outside one the hook doesn't either.
    if (m_inStudio && m_game.oldShipAskToFinish(v))
        return cancel(QStringLiteral("The designer asked about the old-ship panel first. Nothing was sent."));

    // The stock window, made and shown as DesignerGearSaveSc does (audesignerview.cpp:14578-14579), on the
    // heap so a parent going away can't free it twice.
    const game::AuId architect = m_game.sceneAtomId(v);
    game::AuDesignerGearSave* dlg = m_game.newGearSaveDlg(architect, v);
    QPointer<QObject> alive = m_game.gearSaveObject(dlg);
    struct DeleteIfAlive
    {
        QPointer<QObject>& p;
        ~DeleteIfAlive() { delete p.data(); } // through its virtual destructor (D0, checked in init)
    } deleteAfter{alive};

    m_log(QStringLiteral("%1: showing the stock Save to Gear window").arg(m_req.id));
    const int r = m_game.execDialog(fr, dlg);
    if (!alive)
        return cancel(QStringLiteral("The game closed the Save to Gear window. Nothing was sent."));
    const quint32 id = m_game.gearSaveDesignId(dlg);
    if (r != QDialog::Accepted || !id)
        return cancel(QStringLiteral("You closed the Save to Gear window without saving. Nothing was sent."));

    MediaSaveQuestion q;
    q.designId = id;
    q.canCopy = m_game.gearSaveCanCopy(dlg);
    q.canView = m_game.gearSaveCanView(dlg);
    q.useOnce = m_game.gearSaveUseOnce(dlg);
    q.minStance = m_game.gearSaveMinStance(dlg);
    q.mediaName = m_game.gearSaveMediaName(dlg);
    const quint32 empire = m_game.sceneAtomEmpire(v);

    // The entry, built from the list under its lock as DesignerGearSaveSc builds it (14583-14594).
    alignas(16) unsigned char entry[GameBinding::kExchangeEntryStorage];
    bool built = false;
    bool listed = false;
    int state = -1;
    {
        QMutexLocker lock(m_game.libraryListMutex());
        const ScDesignList& list = *m_game.libraryList();
        auto it = list.constFind(id);
        if (it != list.constEnd()) {
            listed = true;
            state = it.value().state;
            q.designName = m_game.entryName(it.value());
            q.stateName = m_game.entryStateName(it.value());
            q.thumbnail = it.value().thumb.copy();
            if (librarylist::canGoOnMedia(state)) {
                m_game.constructExchangeEntry(entry, it.value(), q.canCopy, q.canView, q.useOnce, empire, q.minStance);
                built = true;
            }
        }
    }
    gamelocks::OnExit destroyEntry([&] {
        if (built)
            m_game.destroyExchangeEntry(entry);
    });
    m_result[QStringLiteral("designId")] = double(id);
    m_result[QStringLiteral("designName")] = q.designName;
    m_result[QStringLiteral("media")] = q.mediaName;
    if (!listed)
        return finish(QStringLiteral("Blueprint %1 isn't in the library list any more. Nothing was sent.").arg(id));
    if (!built)
        return finish(QStringLiteral("Blueprint %1 is %2; only final blueprints go on media. Nothing was sent.")
                          .arg(id).arg(q.stateName));

    // The character, and what the chosen slot holds: the server uses up a blank disk or paper but only
    // stores a copy on other storage media (confirmdialog.h). Read as the stock window's ListMedia reads it.
    int commodity = -1;
    gamelocks::withSceneLocked(m_game, v, [&](game::DaPerson* person) {
        if (!person)
            return;
        q.characterName = m_game.avatarOf(person).name;
        commodity = m_game.gearCommodityAt(person, m_game.gearSaveMediaPos(dlg));
    });
    q.mediaKind = mediaKindFor(commodity);
    q.outsideStudio = !m_inStudio;
    static const char* const kKindNames[] = {"unknown", "blankDisk", "paper", "storageMedia"};
    m_result[QStringLiteral("mediaKind")] = QLatin1String(kKindNames[int(q.mediaKind)]);
    m_result[QStringLiteral("characterName")] = q.characterName;
    m_result[QStringLiteral("canCopy")] = q.canCopy;
    m_result[QStringLiteral("canView")] = q.canView;
    m_result[QStringLiteral("useOnce")] = q.useOnce;
    m_result[QStringLiteral("minStance")] = q.minStance;

    // The stock window's own "Confirm save" box has no default button set; this one makes Cancel the default.
    const SaveContext asked = saveContext(v, m_game.runMode());
    const SaveAnswer answer = confirmMediaSave(fr, q);
    if (answer == SaveAnswer::WindowClosed)
        return cancel(QStringLiteral("The game closed the question window. Nothing was sent."));
    if (answer != SaveAnswer::Save)
        return cancel(QStringLiteral("You chose not to write it. Nothing was sent."));
    if (!sameSaveContext(asked, m_game.view(), m_game.runMode()) || m_game.isInDesignEnvironment(v) != m_inStudio)
        return cancel(QStringLiteral("The game changed view or mode while the question was up. Nothing was sent."));
    if (!alive)
        return finish(QStringLiteral("The Save to Gear window went away while the question was up. Nothing was sent."));

    // Listen for the server's in-game answer before sending: the chat thread's packets online, AuApp's
    // own in single player (client/core/auapp.cpp:261, 16510).
    m_replyWatch = std::make_unique<MediaReplyWatch>();
    bool listening = m_replyWatch->watch(m_game.chatChannel(), "ChatReceived(QByteArray)");
    listening = m_replyWatch->watch(qApp, "SoloChatReceived(QByteArray)") || listening;

    // The stock save (audesignerview.cpp:14596): PD_ScExchange op 4 with the entry and the media slot. The
    // same call and the same entry from outside a studio too: only the hook's own refusal is skipped.
    m_game.exchangeSaveToGear(entry, m_game.gearSaveMediaPos(dlg));
    m_result[QStringLiteral("sent")] = true;
    m_log(QStringLiteral("%1: media save sent for blueprint %2%3").arg(m_req.id).arg(id)
              .arg(m_inStudio ? QString() : QStringLiteral(" (outside a studio)")));
    if (!listening) {
        m_result[QStringLiteral("serverReply")] = QJsonValue();
        m_result[QStringLiteral("note")] = QStringLiteral("The hook found no chat signal to hear the server's answer; "
                                                          "look for it in game.");
        return finish();
    }
    m_clock.start();
    QTimer::singleShot(kPollMs, this, [this] { guarded([this] { waitForMediaReply(); }, QStringLiteral("The save was sent.")); });
}

void LibraryJob::waitForMediaReply()
{
    if (m_replyWatch->replied()) {
        const MediaReply r = m_replyWatch->reply();
        m_result[QStringLiteral("serverReply")] = r.text;
        m_result[QStringLiteral("serverOutcome")] = r.outcome;
        m_result[QStringLiteral("replyMs")] = double(m_clock.elapsed());
        return finish();
    }
    if (m_clock.elapsed() > kReplyWaitMs) {
        m_result[QStringLiteral("serverReply")] = QJsonValue();
        m_result[QStringLiteral("note")] = QStringLiteral("No reply from the server within %1 s. %2")
            .arg(kReplyWaitMs / 1000)
            .arg(m_inStudio ? QStringLiteral("Look in game and in your gear.")
                            : QStringLiteral("Sent from outside a studio, where the public server source ignores it; "
                                             "check your gear to be sure."));
        return finish();
    }
    QTimer::singleShot(kPollMs, this, [this] { guarded([this] { waitForMediaReply(); }, QStringLiteral("The save was sent.")); });
}

// --- library-export: DesignerScLibraryOpen, then the opened design to a new .SoH ---

void LibraryJob::exportOpen()
{
    QWidget* v = m_view;
    if (!v || !m_game.isInDesignEnvironment(v))
        return finish(libraryText::leftStudio() + QStringLiteral(" Nothing was sent."));
    if (QApplication::activeModalWidget())
        return finish(QStringLiteral("A game window opened. Nothing was sent."));
    const QString problem = newFileProblem(m_req.file); // again, just before the stock Open
    if (!problem.isEmpty())
        return finish(problem);

    int priorId = 0;
    gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* d, game::DaPerson*) {
        if (d)
            priorId = m_game.designId(d);
    });

    // The stock menu item, run as it is: "lose changes?", the library window, then AuApp::DesignOpen
    // (shipped DesignerScLibraryOpen; source audesignerview.cpp:14182-14232). The choice is read from the
    // window as it closes.
    quint32 chosen = 0;
    bool invoked = false;
    {
        DialogWatch watch("AuDesignLibOpenDlg", [&](QObject* dlg) { chosen = m_game.libOpenDlgDesignId(dlg); });
        m_log(QStringLiteral("%1: running the stock Open from Library").arg(m_req.id));
        invoked = QMetaObject::invokeMethod(v, "DesignerScLibraryOpen", Qt::DirectConnection);
        if (!invoked)
            return finish(QStringLiteral("The designer has no DesignerScLibraryOpen to run. Nothing was sent."));
        if (!watch.seen())
            return cancel(QStringLiteral("The designer didn't show its library window (you kept the open design). "
                                         "Nothing was sent."));
        if (!watch.accepted() || !chosen)
            return cancel(QStringLiteral("You closed the library window without opening a design. Nothing was sent."));
    }
    m_chosenId = chosen;
    m_result[QStringLiteral("designId")] = double(chosen);
    if (int(chosen) == priorId)
        return finish(QStringLiteral("Blueprint %1 was already open in the studio, so the hook can't tell when the "
                                     "server has opened it again. Nothing was written. Open another design first, "
                                     "or use File|Save As.").arg(chosen));
    {
        QMutexLocker lock(m_game.libraryListMutex());
        auto it = m_game.libraryList()->constFind(chosen);
        if (it != m_game.libraryList()->constEnd()) {
            m_chosenThumb = it.value().thumb.copy();
            m_result[QStringLiteral("designName")] = m_game.entryName(it.value());
        }
    }
    m_log(QStringLiteral("%1: blueprint %2 asked for, waiting for the studio").arg(m_req.id).arg(chosen));
    m_clock.start();
    QTimer::singleShot(kPollMs, this, [this] { guarded([this] { exportPoll(); }, QStringLiteral("Nothing was written.")); });
}

void LibraryJob::exportPoll()
{
    QWidget* v = m_view;
    if (!v || !m_game.isInDesignEnvironment(v))
        return finish(libraryText::leftStudio() + QStringLiteral(" The design hadn't arrived. Nothing was written."));
    bool there = false;
    gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* d, game::DaPerson*) {
        there = d && m_game.isSpacecraftDesign(d) && quint32(m_game.designId(d)) == m_chosenId;
    });
    if (there) {
        m_result[QStringLiteral("studioMs")] = double(m_clock.elapsed());
        QTimer::singleShot(kSettleMs, this, [this] { guarded([this] { exportSave(); }, QStringLiteral("Nothing was written.")); });
        return;
    }
    if (m_clock.elapsed() > m_req.timeoutMs)
        return finish(QStringLiteral("The studio didn't show blueprint %1 in time. Nothing was written.").arg(m_chosenId));
    QTimer::singleShot(kPollMs, this, [this] { guarded([this] { exportPoll(); }, QStringLiteral("Nothing was written.")); });
}

void LibraryJob::exportSave()
{
    QWidget* v = m_view;
    if (!v || !m_game.isInDesignEnvironment(v))
        return finish(libraryText::leftStudio() + QStringLiteral(" Nothing was written."));

    // File|Save's writer (DesignerSave / DesignerSaveAs, audesignerview.cpp:13042-13060, 13120-13136): under
    // the scene lock only, DaDesigner::SaveToFile with the avatar as the architect to clear. It takes the
    // studio's own lock itself, so the design lock is not held here. The thumbnail is the library's
    // (a choice; File|Save grabs the view instead).
    bool sameDesign = false;
    gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* d, game::DaPerson*) {
        sameDesign = d && quint32(m_game.designId(d)) == m_chosenId;
    });
    if (!sameDesign)
        return finish(QStringLiteral("The studio's design changed before it could be written. Nothing was written."));
    // The game writes a temporary file beside the target, which is then moved into place without ever
    // replacing a file (exporttarget.h): its writer truncates whatever path it is given.
    bool writerRan = false, gameWrote = false;
    QString writeError;
    const bool saved = writeNewFile(
        m_req.file,
        [&](const QString& temp) {
            writerRan = true;
            gamelocks::withSceneLocked(m_game, v, [&](game::DaPerson* person) {
                if (!person)
                    return;
                game::DaDesigner* studio = m_game.parentDesigner(person);
                if (!studio)
                    return;
                const game::AuId me = m_game.avatarOf(person).id;
                gameWrote = m_game.studioSaveToFile(studio, me, temp, m_chosenThumb.isNull() ? nullptr : &m_chosenThumb);
            });
            return gameWrote;
        },
        &writeError);
    m_result[QStringLiteral("written")] = saved;
    if (!saved && writerRan && !gameWrote)
        return finish(QStringLiteral("The game's writer (DaDesigner::SaveToFile) returned false, so nothing was written. "
                                     "It does that for a design opened view-only, and when it has no design or can't "
                                     "open the file."));
    if (!saved)
        return finish(writeError);

    // Read it back with the game's own loader.
    if (game::AuDesign* d = m_game.loadFromFile(m_req.file)) {
        m_result[QStringLiteral("fileDesignName")] = m_game.designName(d);
        m_result[QStringLiteral("fileDesignId")] = m_game.designId(d);
        m_result[QStringLiteral("fileIsSpacecraft")] = m_game.isSpacecraftDesign(d);
        m_game.destroy(d);
    } else {
        return finish(QStringLiteral("The file was written but the game can't read it back."));
    }
    m_log(QStringLiteral("%1: blueprint %2 written to %3").arg(m_req.id).arg(m_chosenId).arg(m_req.file));
    finish();
}

void LibraryJob::cancel(const QString& why)
{
    m_result[QStringLiteral("cancelled")] = true;
    m_result[QStringLiteral("note")] = why;
    finish();
}

void LibraryJob::finish(const QString& error)
{
    if (m_finished)
        return;
    m_finished = true;
    m_result[QStringLiteral("ok")] = error.isEmpty();
    if (!error.isEmpty())
        m_result[QStringLiteral("error")] = error;
    m_log(QStringLiteral("%1: done%2").arg(m_req.id, error.isEmpty() ? QString() : QStringLiteral(" - ") + error));
    m_done(this);
}
