// SPDX-License-Identifier: MIT
// Who owns what across the hook's calls into the game, so no exit path (an exception included) leaves
// a game object parented to a game widget or freed twice.
#pragma once

#include <QObject>
#include <QPointer>
#include <QWidget>
#include <QVector>

// Owns the stock finalize dialog for one job. On adopting it, the dialog is taken off its parent at
// once (the game constructs it with the designer view as parent, as DesignerFinalize does), so the
// game never deletes it when the view goes. On a normal exit the owner deletes it. If the scope is
// left by an exception, or after leak(), it is left alone instead: its design clone may be half-way
// through a game call, and running its destructor then could crash later. A leaked dialog has no
// parent, so nothing else deletes it either.
class FinalizeDialogOwner
{
public:
    FinalizeDialogOwner();
    ~FinalizeDialogOwner();
    FinalizeDialogOwner(const FinalizeDialogOwner&) = delete;
    FinalizeDialogOwner& operator=(const FinalizeDialogOwner&) = delete;

    void adopt(QObject* dialog);
    void leak(); // the dialog's state is unknown: never delete it
    QObject* get() const { return m_dialog.data(); }
    bool alive() const { return !m_dialog.isNull(); }

private:
    QPointer<QObject> m_dialog;
    int m_uncaughtAtStart;
    bool m_leak = false;
};

// What the save window was shown for: the game's view and run mode at the time. If either has changed
// by the time the player answers, the save is called off.
struct SaveContext
{
    QPointer<QWidget> view;
    QWidget* viewAddress = nullptr; // the view when taken (QPointer alone can't tell a new view at the same address)
    int runMode = -1;
};

SaveContext saveContext(QWidget* view, int runMode);
// True if `now` is the same view (still alive) and run mode as `asked`.
bool sameSaveContext(const SaveContext& asked, QWidget* viewNow, int runModeNow);

// Whether a new request waits for a later poll: while a modal window is up, or while the poll runs inside an
// event loop nested deeper than the one the hook started in. From 2.0.9.1 the game's own File | Open, Finalize
// and library save can spin such a loop while they compress a design (AuBpV2::WorkerScope); a hook job
// started there would run inside the game's half-finished call.
bool requestsWait(bool modalWindowUp, int loopLevel, int startLoopLevel);
// Whether a request is taken now: a status request always is (it only reads, and answers with what the others
// wait for); any other only when nothing makes requests wait.
bool requestRunsNow(bool isStatus, bool busy);

// One poll's handling of the request files, oldest first: every status request is answered now, whatever is
// queued ahead of it; then the oldest other request runs, only if nothing makes requests wait. Stale files
// (left for the expiry pass) are skipped. `waiting` is true when another request is held back.
struct RequestPlan
{
    QVector<int> answerNow; // indexes of the status requests
    int run = -1;           // index of the request to run, or -1
    bool waiting = false;
};
RequestPlan planRequests(const QVector<bool>& isStatus, const QVector<bool>& stale, bool busy);
