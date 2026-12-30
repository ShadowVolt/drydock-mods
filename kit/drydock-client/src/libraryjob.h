// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the order of the stock calls in File|Save Spacecraft to Gear (AuDesignerView::DesignerGearSaveSc) and
// File|Open from Library (AuDesignerView::DesignerScLibraryOpen), which libraryjob.cpp follows.
#pragma once

#include "chatreply.h"
#include "gamebinding.h"
#include "librarylist.h"
#include "libraryrefresh.h"
#include "request.h"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QPointer>

#include <functional>
#include <memory>

// One "library", "media-save" or "library-export" request, run on the GUI thread.
class LibraryJob : public QObject
{
public:
    // `session` outlives the job: it holds what the plugin has asked the server for this client session.
    LibraryJob(const GameBinding& game, LibrarySession& session, const HookRequest& req, const QString& resultsDir,
               std::function<void(const QString&)> log, std::function<void(LibraryJob*)> done);

    void start();
    QJsonObject result() const { return m_result; }

private:
    // Makes sure the client has a list to read, sending at most one "Refresh Blueprints" (LibraryListGate),
    // then runs `next`; or finishes saying the list hasn't come.
    void withList(std::function<void()> next);
    void listLibrary();
    void answerLibrary();
    void waitForMediaReply();
    void mediaSave();
    void exportOpen();
    void exportPoll();
    void exportSave();

    void finish(const QString& error = QString());
    void cancel(const QString& why);
    void guarded(const std::function<void()>& step, const QString& whatFailed);

    const GameBinding& m_game;
    LibrarySession& m_session;
    HookRequest m_req;
    QString m_resultsDir;
    std::function<void(const QString&)> m_log;
    std::function<void(LibraryJob*)> m_done;
    QJsonObject m_result;
    QPointer<QWidget> m_view;
    QPointer<QWidget> m_frame;
    std::unique_ptr<LibraryListGate> m_gate;
    std::unique_ptr<ListSettler> m_settler;
    std::unique_ptr<MediaReplyWatch> m_replyWatch;
    RefreshPolicy m_policy;
    bool m_filledByClient = false; // the single-player client answered inside this job's request call
    bool m_sentThisJob = false;    // this job sent the list request
    bool m_oneMore = false;        // the session may still send one more automatic request
    bool m_settled = false;
    QList<librarylist::Item> m_items;
    bool m_inStudio = false;

    quint32 m_chosenId = 0;
    QImage m_chosenThumb;
    QElapsedTimer m_clock;
    bool m_finished = false;
};
