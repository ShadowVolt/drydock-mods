// SPDX-License-Identifier: MIT
// Getting a fresh library list before the hook reads or shows it.
//
// The client keeps no library list of its own until it asks for one: the list is empty after every
// start until "Refresh Blueprints" is pressed (the user, 2026-12-01). That button calls
// AuApp::ScLibraryRequestDesigns (designer/core/audesignlibopendlg.cpp:215-217 and
// audesignergearsave.cpp:268-270, under the game source's src/lib), which sends PD_ScLibrary op 1
// (client/core/auapp.cpp:12398-12427). The server's answer (DtChatChannel::DesignerArchitectListSc,
// app/servers/scene/dtchatchannel.cpp:7965-8012) replaces the client's list and AuApp emits
// ScLibraryUpdated (client/communications/dtclientchat.cpp:630-660, client/core/auapp.cpp:1833).
// On the first request after joining a server, the server only starts loading the designs and says
// so as a thought ("A librarian is retrieving my spacecraft designs...", dtchatchannel.cpp:7969-7976),
// and sends no list.
//
// The server is shared, so the hook asks sparingly (the user's rule): at most two Refresh Blueprints
// per client session on its own, one per user action, and none while the client's list has entries (the
// player's own refresh counts). The second is allowed only because a first request outside a studio can
// only start the server's load (above): if the first brought no list and the list is still empty when the
// player's next action runs, that action asks once more (the user's ruling "Allow one more", 2026-12-01).
// Otherwise the hook asks only when the request says so (`refresh`), and then once. No timer sends
// anything: within an action it sends at most one request and then only reads the client's own list.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>

// Counts the emissions of one signal of one object, connected by the signal's name, so the hook needs
// nothing from the game's headers to hear AuApp::ScLibraryUpdated.
class SignalLatch : public QObject
{
    Q_OBJECT
public:
    // `signature` as Qt normalizes it, e.g. "ScLibraryUpdated()". False if the object has no such signal.
    bool watch(QObject* sender, const char* signature);
    int count() const { return m_count; }
    void reset() { m_count = 0; }

public slots:
    void fire();

private:
    int m_count = 0;
};

struct RefreshPolicy
{
    int waitMs = 8000; // a choice: how long to wait for the answer to the one request; the server's answer
                       // normally comes in well under a second
};

// After the one request, what to do: wait, take the answer, or stop. There is no "send again".
enum class RefreshAction { Wait, Answered, GiveUp };
RefreshAction waitAction(qint64 msSinceRequest, bool answered, const RefreshPolicy& p);

// Sends one request (the stock call) in start() and waits for the answer signal, `waitMs` at most.
// It never sends again. `done(answered)` is called once at the end.
class LibraryRefresher : public QObject
{
public:
    LibraryRefresher(QObject* signalSender, const char* signature, std::function<void()> send,
                     std::function<void(bool answered)> done, RefreshPolicy policy = RefreshPolicy());

    // False (and nothing sent) if the sender has no such signal.
    bool start();
    // True when the answer was emitted inside the request call itself. Only the single-player client
    // answers that way: it fills the list from its own copy of your designs before the call returns
    // (client/core/auapp.cpp:12400-12416). A server's answer arrives later, from the chat thread.
    bool answeredInCall() const { return m_answeredInCall; }

private:
    void tick();
    void end();

    QObject* m_sender;
    QByteArray m_signature;
    std::function<void()> m_send;
    std::function<void(bool)> m_done;
    RefreshPolicy m_policy;
    SignalLatch m_latch;
    QTimer m_timer; // only checks the latch and the clock
    QElapsedTimer m_sinceSend;
    bool m_finished = false;
    bool m_answeredInCall = false;
};

// --- Per client session: when the hook may ask at all ---

// Where the session's automatic requests stand.
// Unused:  no library action yet.
// OneMore: the first automatic request brought no list; the next action may ask once more, if the list is
//          still empty then.
// Spent:   no more automatic requests this session (a list was seen, the second was sent, or a `refresh`
//          request already asked again).
enum class AutomaticRefresh { Unused, OneMore, Spent };

// Lives as long as the plugin, which is loaded once per client process.
struct LibrarySession
{
    AutomaticRefresh automatic = AutomaticRefresh::Unused;
    int automaticSent = 0; // the automatic requests sent this session: 2 at most
    int requestsSent = 0;  // every list request the hook has sent in this session, `refresh` ones included
};

enum class RefreshPlan { Send, ReadLocal };

// `askedToRefresh` (the request's `refresh`) sends one. Otherwise one only while the client's list is
// empty and the session's automatic requests aren't spent.
RefreshPlan planLibraryRefresh(const LibrarySession& s, bool listHasEntries, bool askedToRefresh);

// What one user action does before it reads the list: decides with planLibraryRefresh, sends at most one
// request through LibraryRefresher and waits for its answer, or reads nothing and sends nothing.
class LibraryListGate : public QObject
{
public:
    struct Outcome
    {
        bool sent = false;           // one request was sent by this action
        bool answered = false;       // and the client said its list was refilled
        bool answeredInCall = false; // inside the call (single player)
        bool listHasEntries = false; // the client's list at the end, read locally
        bool oneMoreAllowed = false; // the next action may send one more automatic request
    };

    LibraryListGate(LibrarySession& session, QObject* signalSender, const char* signature,
                    std::function<bool()> listHasEntries, std::function<void()> send,
                    std::function<void(const Outcome&)> done, RefreshPolicy policy = RefreshPolicy());

    // False if the sender has no such signal: then nothing is sent and the session is unchanged.
    // Otherwise `done` is called once, inside start() when nothing is sent.
    bool start(bool askedToRefresh);

private:
    LibrarySession& m_session;
    QObject* m_sender;
    QByteArray m_signature;
    std::function<bool()> m_listHasEntries;
    std::function<void()> m_send;
    std::function<void(const Outcome&)> m_done;
    RefreshPolicy m_policy;
    std::unique_ptr<LibraryRefresher> m_refresher;
};

// --- After an answer: is the list steady, and what may the result claim? ---

struct SettlePolicy
{
    int gapMs = 1000; // a choice: the client fills the list in moments, one entry per lock
    int maxReads = 6; // a choice
};

// Reads the list until two reads `gapMs` apart agree and no new answer (signal) came between them,
// `maxReads` at most. The client clears and refills the list entry by entry, each under its own lock
// (client/core/auclientglobal.cpp:1374-1387, from the chat thread), so a read made while a later answer
// is arriving can see half a list. It waits before the first read too.
class ListSettler : public QObject
{
public:
    ListSettler(QObject* signalSender, const char* signature, std::function<QByteArray()> read,
                std::function<void(bool settled, int reads)> done, SettlePolicy policy = SettlePolicy());

    // False (and nothing read) if the sender has no such signal.
    bool start();

private:
    void readOnce();

    QObject* m_sender;
    QByteArray m_signature;
    std::function<QByteArray()> m_read;
    std::function<void(bool, int)> m_done;
    SettlePolicy m_policy;
    SignalLatch m_latch;
    QTimer m_timer;
    QByteArray m_previous;
    int m_signalsAtPrevious = 0;
    int m_reads = 0;
    bool m_finished = false;
};

struct ListVerdict
{
    bool ok = false;
    bool mayBeIncomplete = true;
    QString error;
};

// What a library result may claim. `filledByClient`: the single-player client filled the list from its
// own copy (LibraryRefresher::answeredInCall), the only case the hook can vouch for. A server's list is
// always "may be incomplete": the server adds your designs from its database in one go some time after
// the first request (app/servers/scene/dtdb.cpp:695-750), and the client can't see when. An empty
// server list is an error, never "no designs".
// `oneMore`: this action's request was the session's first automatic one and the next action may ask once
// more by itself (LibraryListGate::Outcome::oneMoreAllowed); the empty-answer text says so.
ListVerdict judgeLibraryList(bool filledByClient, bool settled, int count, bool oneMore = false);
