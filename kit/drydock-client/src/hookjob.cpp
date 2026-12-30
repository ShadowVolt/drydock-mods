// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE).
// The steps below follow the stock client in order. Source citations are under the source's src/lib;
// where the shipped 2.0.7 client differs from the source, the shipped client is followed and the
// difference is noted.
#include "hookjob.h"

#include "confirmdialog.h"
#include "gamelocks.h"
#include "lifetimes.h"
#include "pngstamp.h"
#include "thumbnail.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QOpenGLWidget>
#include <QProgressDialog>
#include <QTimer>

#include <climits>
#include <exception>

namespace {

// FinalizeDesign needs a QProgressDialog& and calls setValue on it per part. Once a window-modal
// progress dialog has been shown, every setValue runs the whole event loop (Qt 5.15), which keeps the
// designer view rendering in the middle of finalize. This one is never shown: non-modal, a minimum
// duration that never elapses, and setVisible(true) ignored, so setValue never pumps events.
class QuietProgressDialog : public QProgressDialog
{
public:
    QuietProgressDialog()
    {
        setWindowModality(Qt::NonModal);
        setMinimumDuration(INT_MAX);
        setAutoClose(false);
        setAutoReset(false);
    }
    void setVisible(bool visible) override
    {
        if (!visible)
            QProgressDialog::setVisible(false);
    }
};

QJsonArray toJson(const QStringList& list)
{
    QJsonArray a;
    for (const QString& s : list)
        a.append(s);
    return a;
}

constexpr int kPollMs = 250;
constexpr int kSettleMs = 1000; // after the studio has the design, let the view draw it before the grab
constexpr qint64 kMaxThumbnailFileBytes = 64LL * 1024 * 1024;
constexpr qint64 kMaxDesignFileBytes = 512LL * 1024 * 1024; // a choice: far above any design the game sends

} // namespace

HookJob::HookJob(const GameBinding& game, const HookRequest& req, const QString& resultsDir,
                 std::function<void(const QString&)> log, std::function<void(HookJob*)> done)
    : m_game(game), m_req(req), m_resultsDir(resultsDir), m_log(std::move(log)), m_done(std::move(done))
{
    m_result[QStringLiteral("id")] = req.id;
    m_result[QStringLiteral("op")] = QStringLiteral("finalize");
    m_result[QStringLiteral("mode")] = req.mode == HookRequest::InDesigner ? QStringLiteral("designer")
                                                                          : QStringLiteral("anywhere");
    m_result[QStringLiteral("file")] = req.file;
    m_result[QStringLiteral("passed")] = false;
    m_result[QStringLiteral("saveCalled")] = false;
    m_result[QStringLiteral("cancelled")] = false;
    m_result[QStringLiteral("messages")] = QJsonArray();
}

void HookJob::start()
{
    m_result[QStringLiteral("runMode")] = m_game.runMode();
    try {
        if (!QFileInfo(m_req.file).isFile())
            return finish(QStringLiteral("The file %1 doesn't exist.").arg(m_req.file));
        m_view = m_game.view();
        m_frame = m_game.frame();
        if (!m_view || !m_frame)
            return finish(QStringLiteral("The game isn't showing the world or the designer yet."));
        if (QApplication::activeModalWidget())
            return finish(QStringLiteral("A game dialog is open. Close it and try again."));
        if (!m_req.thumbnail.isEmpty()) {
            // The picture file, and which design it says it was rendered from (pngstamp.h). The .SoH is
            // hashed here, just before the game reads it.
            QString err;
            QByteArray png, soh;
            if (!readWholeFile(m_req.thumbnail, kMaxThumbnailFileBytes, &png, &err))
                return finish(err);
            m_thumbnail = thumbnailFromData(png, &err);
            if (m_thumbnail.isNull())
                return finish(QStringLiteral("Couldn't read the thumbnail image %1.").arg(m_req.thumbnail));
            if (!readWholeFile(m_req.file, kMaxDesignFileBytes, &soh, &err))
                return finish(err);
            m_thumbnailOrigin = thumbnailOrigin(png, soh, &m_stampedHash);
            m_designHash = sha256Hex(soh);
        } else {
            m_thumbnailOrigin = ThumbnailOrigin::DesignerView; // taken later, from the design on screen
        }
        if (m_req.mode == HookRequest::InDesigner)
            startInDesigner();
        else
            startAnywhere();
    } catch (const std::exception& e) {
        finish(QStringLiteral("The game threw an error: %1").arg(QString::fromLocal8Bit(e.what())));
    } catch (...) {
        finish(QStringLiteral("The game threw an error."));
    }
}

// In the designer: File|Open without the file dialog, wait until the studio holds the design, then
// finalize the studio's design as Design|Finalize does.
void HookJob::startInDesigner()
{
    QWidget* v = m_view;
    QWidget* fr = m_frame;
    // A practical precondition, not a policy: this mode uses the designer's own load and finalize.
    // DesignerFinalize checks the same (designer/core/audesignerview.cpp:14603).
    if (!m_game.isInDesignEnvironment(v))
        return finish(QStringLiteral("Open the designer first (from a Design Studio or a ship's designer terminal), or use \"anywhere\" mode."));
    if (m_game.designMode(v) != GameBinding::kDesignSpacecraft)
        return finish(QStringLiteral("Switch the designer to spacecraft mode first."));

    // DesignerOpen: warn against losing the current design (audesignerview.cpp:12534).
    m_log(QStringLiteral("%1: asking the designer about unsaved changes").arg(m_req.id));
    if (!m_game.confirmLoseChanges(v))
        return cancel(QStringLiteral("You kept the design that was open."));
    if (!m_view || !m_frame)
        return finish(QStringLiteral("The designer closed."));
    // Shipped client only: leave the old-ship panel first.
    if (!m_game.confirmLeaveOldMode(fr))
        return cancel(QStringLiteral("You stayed in the old-ship panel."));
    if (!m_view || !m_frame)
        return finish(QStringLiteral("The designer closed."));

    game::AuDesign* d = m_game.loadFromFile(m_req.file); // audesignerview.cpp:12560
    if (!d)
        return finish(QStringLiteral("The game couldn't read %1 as a design.").arg(m_req.file));
    recheckDesignFile();
    if (!m_game.isSpacecraftDesign(d)) {
        m_game.destroy(d);
        return finish(QStringLiteral("%1 isn't a spacecraft design.").arg(m_req.file));
    }
    const QString name = m_game.designName(d);
    m_result[QStringLiteral("designName")] = name;
    if (name.trimmed().isEmpty()) {
        m_game.destroy(d);
        return finish(QStringLiteral("The design has no name, and the game won't save a design without one."));
    }

    // What the studio should end up holding: the file's design as DaDesigner::LoadedFromFile stores it,
    // with the architect cleared again for the comparison. Taken before DesignerLoadedFromFile, which in
    // single-user mode writes the architect into `d` itself.
    if (game::AuDesign* c = m_game.clone(d)) {
        m_game.normalizeAsStudioLoad(c);
        m_expectedPack = m_game.pack(c);
        m_game.destroy(c);
    }
    m_expectedPackRepaired.clear();
    if (palette::serverModeNow()) {
        if (game::AuDesign* c = m_game.clone(d)) {
            m_game.normalizeAsStudioLoad(c, true);
            m_expectedPackRepaired = m_game.pack(c);
            m_game.destroy(c);
        }
    }

    // The shipped DesignerOpen's order: EndCommand(0), SetOldShipMode(false), DesignerLoadedFromFile,
    // delete (source audesignerview.cpp:12564-12567 has EndCommands, DesignerLoadedFromFile, delete).
    m_game.endCommands(v);
    m_game.setOldShipMode(fr, false);
    const bool sizeOk = m_game.designerLoadedFromFile(d);
    m_game.destroy(d);
    if (!sizeOk)
        return finish(QStringLiteral("The blueprint data is too large. The file cannot be sent to the server."));
    // Online, DesignerLoadedFromFile can run an event loop while it compresses (2.0.9.1, AuBpV2::WorkerScope).
    if (!m_view || !m_frame)
        return finish(QStringLiteral("The designer closed."));
    m_game.afterOpenSucceeded(v, fr, m_req.file);
    m_log(QStringLiteral("%1: loaded %2 into the designer, waiting for the studio").arg(m_req.id, m_req.file));

    m_clock.start();
    QTimer::singleShot(kPollMs, this, [this] { pollStudio(); });
}

bool HookJob::studioMatches(QString* why)
{
    QWidget* v = m_view;
    if (!v)
        return false;
    game::AuDesign* copy = nullptr;
    game::AuId archId;
    // Same locking as DesignerFinalize (gamelocks.h); both locks are released however this ends.
    gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* sd, game::DaPerson* person) {
        if (sd && m_game.isSpacecraftDesign(sd)) {
            archId = m_game.avatarOf(person).id;
            copy = m_game.clone(sd);
        }
    });
    if (!copy) {
        *why = QStringLiteral("no spacecraft design in the studio");
        return false;
    }
    // The studio's copy carries the avatar as architect (auatominterface.cpp:450-464); clear it the way
    // a file save does (audesign.cpp:2464-2469) and compare the packed bytes with the file's.
    m_game.clearArchitectForFileSave(copy, archId);
    m_game.normalizeAsStudioLoad(copy);
    const QByteArray got = m_game.pack(copy);
    m_game.destroy(copy);
    if (!matchesExpected(got)) {
        *why = QStringLiteral("studio design differs (%1 bytes vs %2 from the file)").arg(got.size()).arg(m_expectedPack.size());
        return false;
    }
    return true;
}

void HookJob::pollStudio()
{
    if (m_finished)
        return;
    try {
        if (!m_view || !m_game.isInDesignEnvironment(m_view))
            return finish(QStringLiteral("The designer closed before the studio showed the design."));
        QString why;
        if (studioMatches(&why)) {
            m_log(QStringLiteral("%1: the studio has the design after %2 ms").arg(m_req.id).arg(m_clock.elapsed()));
            m_result[QStringLiteral("studioMs")] = double(m_clock.elapsed());
            QTimer::singleShot(kSettleMs, this, [this] { finalizeFromStudio(); });
            return;
        }
        m_lastMismatch = why;
        if (m_clock.elapsed() > m_req.timeoutMs)
            return finish(QStringLiteral("The design is open in the editor, but the studio didn't show it in time "
                                         "(%1). Nothing was finalized.").arg(m_lastMismatch));
        QTimer::singleShot(kPollMs, this, [this] { pollStudio(); });
    } catch (...) {
        finish(QStringLiteral("The game threw an error while the hook waited for the studio."));
    }
}

void HookJob::finalizeFromStudio()
{
    if (m_finished)
        return;
    try {
        QWidget* v = m_view;
        if (!v || !m_game.isInDesignEnvironment(v))
            return finish(QStringLiteral("The designer closed."));
        if (QApplication::activeModalWidget())
            return finish(QStringLiteral("A game dialog opened. Nothing was finalized."));

        // The thumbnail: the designer view's own grab once the design is showing, unless a file was given.
        // Taken here, before finalize, never during it (DesignerFinalize grabs first too, 14615).
        if (m_thumbnail.isNull()) {
            auto* gl = qobject_cast<QOpenGLWidget*>(v);
            if (!gl)
                return finish(QStringLiteral("The designer view isn't an OpenGL widget."));
            QString err;
            m_thumbnail = thumbnailFromGrab(gl->grabFramebuffer(), &err);
            if (m_thumbnail.isNull())
                return finish(err);
        }
        if (!thumbnailWithinLimit(m_thumbnail))
            return finish(QStringLiteral("The thumbnail is over 256 pixels; the server would drop the design."));

        // Construct the stock dialog from the studio's design under the same locks as DesignerFinalize
        // (gamelocks.h). The design is checked once more under the lock so a later edit can't slip in.
        // The owner takes the dialog off the view the moment it exists (lifetimes.h).
        game::AuScFinalizeDlg* dlg = nullptr;
        FinalizeDialogOwner owner;
        QString stale;
        gamelocks::withStudioDesignLocked(m_game, v, [&](const game::AuDesign* sd, game::DaPerson* person) {
            if (!sd || !m_game.isSpacecraftDesign(sd))
                return;
            const GameBinding::Avatar av = m_game.avatarOf(person);
            game::AuDesign* copy = m_game.clone(sd);
            m_game.clearArchitectForFileSave(copy, av.id);
            m_game.normalizeAsStudioLoad(copy);
            const bool same = matchesExpected(m_game.pack(copy));
            m_game.destroy(copy);
            if (!same) {
                stale = QStringLiteral("The studio's design changed before finalize. Nothing was finalized.");
                return;
            }
            m_characterName = av.name;
            dlg = m_game.newFinalizeDlg(*sd, m_thumbnail, av.id, av.name, v);
            owner.adopt(m_game.dlgObject(dlg));
        });
        if (!dlg)
            return finish(stale.isEmpty() ? QStringLiteral("There was no design in the studio to finalize.") : stale);
        finalizeAndSave(dlg, owner, m_result.value(QStringLiteral("designName")).toString());
    } catch (...) {
        finish(QStringLiteral("The game threw an error during finalize. Nothing was saved."));
    }
}

// From anywhere: no studio. The design is loaded into memory, the stock dialog's constructor sets the
// architect to the avatar (as the server's File|Open path does), and the same finalize and save run.
void HookJob::startAnywhere()
{
    QWidget* v = m_view;
    if (!thumbnailWithinLimit(m_thumbnail))
        return finish(QStringLiteral("A thumbnail image of at most 256 pixels is needed."));

    game::AuDesign* d = m_game.loadFromFile(m_req.file);
    if (!d)
        return finish(QStringLiteral("The game couldn't read %1 as a design.").arg(m_req.file));
    recheckDesignFile();
    if (!m_game.isSpacecraftDesign(d)) {
        m_game.destroy(d);
        return finish(QStringLiteral("%1 isn't a spacecraft design.").arg(m_req.file));
    }
    const QString name = m_game.designName(d);
    m_result[QStringLiteral("designName")] = name;
    if (name.trimmed().isEmpty()) {
        m_game.destroy(d);
        return finish(QStringLiteral("The design has no name, and the game won't save a design without one."));
    }

    game::AuScFinalizeDlg* dlg = nullptr;
    FinalizeDialogOwner owner;
    gamelocks::withSceneLocked(m_game, v, [&](game::DaPerson* person) {
        if (!person)
            return;
        const GameBinding::Avatar av = m_game.avatarOf(person);
        m_characterName = av.name;
        dlg = m_game.newFinalizeDlg(*d, m_thumbnail, av.id, av.name, v);
        owner.adopt(m_game.dlgObject(dlg));
    });
    m_game.destroy(d); // the dialog holds its own clone
    if (!dlg)
        return finish(QStringLiteral("There's no avatar in the scene yet."));
    m_log(QStringLiteral("%1: loaded %2 into memory").arg(m_req.id, m_req.file));
    finalizeAndSave(dlg, owner, name);
}

void HookJob::finalizeAndSave(game::AuScFinalizeDlg* dlg, FinalizeDialogOwner& owner, const QString& designName)
{
    // The caller's owner deletes the dialog when its scope ends, or leaves it alone if a game call on
    // the dialog's clone threw (lifetimes.h).
    m_result[QStringLiteral("characterName")] = m_characterName;
    game::AuDesign* design = m_game.dlgDesign(dlg);
    if (!m_game.isSpacecraftDesign(design))
        return finish(QStringLiteral("The finalize dialog didn't hold a spacecraft design."));

    // The real finalize, on the dialog's clone, exactly as DoSpacecraft calls it (vtable +0x60), but
    // with a progress dialog that is never shown (see QuietProgressDialog).
    QStringList msgs;
    bool passed = false;
    {
        QuietProgressDialog progress;
        m_log(QStringLiteral("%1: finalizing").arg(m_req.id));
        QElapsedTimer t;
        t.start();
        try {
            passed = m_game.finalizeDesign(design, msgs, progress);
        } catch (...) {
            // The clone's state is unknown; leave it alone rather than run its destructor. The dialog
            // has no parent, so nothing else deletes it either.
            owner.leak();
            return finish(QStringLiteral("The game's finalize threw an error. Nothing was saved."));
        }
        m_result[QStringLiteral("finalizeMs")] = double(t.elapsed());
    }
    m_result[QStringLiteral("passed")] = passed;
    m_result[QStringLiteral("messages")] = toJson(msgs);
    m_log(QStringLiteral("%1: finalize %2, %3 messages").arg(m_req.id, passed ? QStringLiteral("passed") : QStringLiteral("failed")).arg(msgs.size()));

    const QString png = QDir(m_resultsDir).filePath(m_req.id + QStringLiteral(".png"));
    m_thumbnail.save(png, "PNG");
    m_result[QStringLiteral("thumbnail")] = thumbnailInfo();

    if (!passed)
        return finish(); // not an error in the hook: the report says why

    // The "OK to save?" step. Stock asks the same after a pass (DoSpacecraft's "Press 'Ok' to save").
    QWidget* parent = m_frame ? m_frame.data() : nullptr;
    const SaveContext asked = saveContext(m_game.view(), m_game.runMode());
    SaveQuestion q;
    q.designName = designName;
    q.fileName = QFileInfo(m_req.file).fileName();
    q.characterName = m_characterName;
    q.thumbnail = m_thumbnail;
    q.report = msgs;
    q.runMode = asked.runMode;
    q.origin = m_thumbnailOrigin;
    bool savedAnyway = false;
    const SaveAnswer answer = confirmLibrarySave(parent, q, &savedAnyway);
    m_result[QStringLiteral("savedAnyway")] = savedAnyway;
    if (answer == SaveAnswer::WindowClosed)
        return cancel(QStringLiteral("The game closed the save window while the question was up. Nothing was saved."));
    if (answer != SaveAnswer::Save)
        return cancel(QStringLiteral("You chose not to save."));
    // The question can stay up a long time: save only into the game it was asked about.
    if (!sameSaveContext(asked, m_game.view(), m_game.runMode()))
        return cancel(QStringLiteral("The game changed view or mode while the question was up. Nothing was saved."));
    if (!owner.alive())
        return finish(QStringLiteral("The finalize dialog went away while the question was up. Nothing was saved."));

    // The stock save, on the same object FinalizeDesign just ran on (DesignerFinalize 14646 with id 0).
    const bool sizeOk = m_game.libraryFinalizeDesign(design);
    m_result[QStringLiteral("saveCalled")] = true;
    m_result[QStringLiteral("sizeOk")] = sizeOk;
    if (!sizeOk)
        return finish(QStringLiteral("The blueprint data is too large. The finalized spacecraft design cannot be sent to the server."));
    m_log(QStringLiteral("%1: save called (run mode %2)").arg(m_req.id).arg(m_game.runMode()));
    finish();
}

void HookJob::recheckDesignFile()
{
    if (m_designHash.isEmpty())
        return; // no thumbnail file was checked against it
    QByteArray soh;
    QString err;
    const QByteArray after = readWholeFile(m_req.file, kMaxDesignFileBytes, &soh, &err) ? sha256Hex(soh) : QByteArray();
    if (after != m_designHash) {
        m_result[QStringLiteral("designChangedDuringLoad")] = true;
        m_log(QStringLiteral("%1: %2 changed while it was loaded; the thumbnail no longer counts as this file's")
                  .arg(m_req.id, m_req.file));
    }
    m_thumbnailOrigin = originAfterLoad(m_thumbnailOrigin, m_designHash, after);
}

QJsonObject HookJob::thumbnailInfo() const
{
    QJsonObject t;
    t[QStringLiteral("width")] = m_thumbnail.width();
    t[QStringLiteral("height")] = m_thumbnail.height();
    t[QStringLiteral("format")] = m_thumbnail.format() == QImage::Format_RGB32 ? QStringLiteral("RGB32")
                                                                               : QString::number(int(m_thumbnail.format()));
    t[QStringLiteral("origin")] = originName(m_thumbnailOrigin);
    if (!m_designHash.isEmpty())
        t[QStringLiteral("designSha256")] = QString::fromLatin1(m_designHash);
    if (!m_stampedHash.isEmpty())
        t[QStringLiteral("stampedSha256")] = QString::fromLatin1(m_stampedHash.left(128));
    t[QStringLiteral("file")] = m_req.id + QStringLiteral(".png");
    t[QStringLiteral("source")] = m_req.thumbnail.isEmpty() ? QStringLiteral("designer view") : m_req.thumbnail;
    return t;
}

void HookJob::cancel(const QString& why)
{
    m_result[QStringLiteral("cancelled")] = true;
    m_result[QStringLiteral("note")] = why;
    finish();
}

void HookJob::finish(const QString& error)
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
