// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the order of the stock calls in File|Open (AuDesignerView::DesignerOpen) and Finalize
// (AuDesignerView::DesignerFinalize, AuScFinalizeDlg::DoSpacecraft), which hookjob.cpp follows.
#pragma once

#include "gamebinding.h"
#include "lifetimes.h"
#include "pngstamp.h"
#include "request.h"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <functional>

// One finalize request, run on the GUI thread in small steps driven by single-shot timers.
class HookJob : public QObject
{
public:
    HookJob(const GameBinding& game, const HookRequest& req, const QString& resultsDir,
            std::function<void(const QString&)> log, std::function<void(HookJob*)> done);

    void start();
    QJsonObject result() const { return m_result; }

private:
    void startInDesigner();
    void startAnywhere();
    void pollStudio();
    void finalizeFromStudio();
    bool studioMatches(QString* why);
    // Runs the real finalize on the dialog's clone, asks the player, and saves only on a pass and an OK.
    // `owner` holds the dialog (lifetimes.h): it deletes it, or leaks it if a game call on it threw.
    void finalizeAndSave(game::AuScFinalizeDlg* dlg, FinalizeDialogOwner& owner, const QString& designName);
    // After the game's load: hashes the .SoH again; if it changed since the thumbnail check, the
    // thumbnail no longer counts as this file's.
    void recheckDesignFile();

    void finish(const QString& error = QString());
    void cancel(const QString& why);
    QJsonObject thumbnailInfo() const;

    const GameBinding& m_game;
    HookRequest m_req;
    QString m_resultsDir;
    std::function<void(const QString&)> m_log;
    std::function<void(HookJob*)> m_done;

    QJsonObject m_result;
    QPointer<QWidget> m_view;
    QPointer<QWidget> m_frame;
    QImage m_thumbnail;
    ThumbnailOrigin m_thumbnailOrigin = ThumbnailOrigin::NotMarked;
    QByteArray m_designHash;  // SHA-256 of the .SoH, when a thumbnail file was given
    QByteArray m_stampedHash; // the hash the thumbnail file carries, if any
    QByteArray m_expectedPack; // the file's design, normalized as the studio stores it
    // paletteFullSizeServers: the client skipped its repair, but the listed server may still run its own (a stock
    // build does, a build without the repair doesn't). The repaired copy, so either outcome matches.
    QByteArray m_expectedPackRepaired;
    bool matchesExpected(const QByteArray& got) const
    {
        return got == m_expectedPack || (!m_expectedPackRepaired.isEmpty() && got == m_expectedPackRepaired);
    }
    QString m_characterName;   // the avatar the finalize dialog was made for
    QElapsedTimer m_clock;
    QString m_lastMismatch;
    bool m_finished = false;
};
