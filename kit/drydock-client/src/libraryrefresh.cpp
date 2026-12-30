// SPDX-License-Identifier: MIT
#include "libraryrefresh.h"

#include <QMetaMethod>

bool SignalLatch::watch(QObject* sender, const char* signature)
{
    if (!sender)
        return false;
    const QMetaObject* mo = sender->metaObject();
    const int si = mo->indexOfSignal(QMetaObject::normalizedSignature(signature).constData());
    if (si < 0)
        return false;
    const int fi = metaObject()->indexOfSlot("fire()");
    return bool(QObject::connect(sender, mo->method(si), this, metaObject()->method(fi)));
}

void SignalLatch::fire()
{
    ++m_count;
}

RefreshAction waitAction(qint64 msSinceRequest, bool answered, const RefreshPolicy& p)
{
    if (answered)
        return RefreshAction::Answered;
    if (msSinceRequest < p.waitMs)
        return RefreshAction::Wait;
    return RefreshAction::GiveUp;
}

LibraryRefresher::LibraryRefresher(QObject* signalSender, const char* signature, std::function<void()> send,
                                   std::function<void(bool)> done, RefreshPolicy policy)
    : m_sender(signalSender), m_signature(signature), m_send(std::move(send)), m_done(std::move(done)),
      m_policy(policy)
{
    m_timer.setInterval(100);
    QObject::connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
}

bool LibraryRefresher::start()
{
    // Connected only now, so an answer that came before the request isn't counted.
    if (!m_latch.watch(m_sender, m_signature.constData()))
        return false;
    // The one request. Nothing in this class sends anywhere else.
    m_sinceSend.start();
    m_send(); // in single-player the answer is emitted inside this call
    if (m_latch.count() > 0) {
        m_answeredInCall = true;
        end();
        return true;
    }
    m_timer.start();
    return true;
}

void LibraryRefresher::tick()
{
    if (m_finished)
        return;
    if (waitAction(m_sinceSend.elapsed(), m_latch.count() > 0, m_policy) != RefreshAction::Wait)
        end();
}

void LibraryRefresher::end()
{
    m_finished = true;
    m_timer.stop();
    QObject::disconnect(m_sender, nullptr, &m_latch, nullptr);
    m_done(m_latch.count() > 0);
}

RefreshPlan planLibraryRefresh(const LibrarySession& s, bool listHasEntries, bool askedToRefresh)
{
    if (askedToRefresh)
        return RefreshPlan::Send;
    if (listHasEntries || s.automatic == AutomaticRefresh::Spent)
        return RefreshPlan::ReadLocal;
    return RefreshPlan::Send;
}

LibraryListGate::LibraryListGate(LibrarySession& session, QObject* signalSender, const char* signature,
                                 std::function<bool()> listHasEntries, std::function<void()> send,
                                 std::function<void(const Outcome&)> done, RefreshPolicy policy)
    : m_session(session), m_sender(signalSender), m_signature(signature),
      m_listHasEntries(std::move(listHasEntries)), m_send(std::move(send)), m_done(std::move(done)), m_policy(policy)
{
}

bool LibraryListGate::start(bool askedToRefresh)
{
    {
        SignalLatch probe; // only to learn that the signal exists before the session is touched
        if (!probe.watch(m_sender, m_signature.constData()))
            return false;
    }
    const bool hadEntries = m_listHasEntries();
    const RefreshPlan plan = planLibraryRefresh(m_session, hadEntries, askedToRefresh);
    // Only the session's first automatic request can earn one more, and only by bringing no list.
    const bool firstAutomatic =
        plan == RefreshPlan::Send && !askedToRefresh && m_session.automatic == AutomaticRefresh::Unused;
    // Spent from here on unless the first automatic request ends with an empty list (below). A list seen
    // now, a `refresh` request or a second automatic request all end the automatic ones.
    m_session.automatic = AutomaticRefresh::Spent;
    if (plan == RefreshPlan::ReadLocal) {
        Outcome o;
        o.listHasEntries = hadEntries;
        m_done(o);
        return true;
    }
    ++m_session.requestsSent;
    if (!askedToRefresh)
        ++m_session.automaticSent;
    m_refresher = std::make_unique<LibraryRefresher>(
        m_sender, m_signature.constData(), m_send,
        [this, firstAutomatic](bool answered) {
            Outcome o;
            o.sent = true;
            o.answered = answered;
            o.answeredInCall = m_refresher->answeredInCall();
            o.listHasEntries = m_listHasEntries();
            if (firstAutomatic && !o.listHasEntries && m_session.automatic == AutomaticRefresh::Spent) {
                // No list from the first one: the server may only have started loading. The next user
                // action may ask once more; nothing is sent until then.
                m_session.automatic = AutomaticRefresh::OneMore;
                o.oneMoreAllowed = true;
            }
            m_done(o);
        },
        m_policy);
    m_refresher->start(); // the signal was found above, so this sends the request
    return true;
}

ListSettler::ListSettler(QObject* signalSender, const char* signature, std::function<QByteArray()> read,
                         std::function<void(bool, int)> done, SettlePolicy policy)
    : m_sender(signalSender), m_signature(signature), m_read(std::move(read)), m_done(std::move(done)),
      m_policy(policy)
{
    m_timer.setSingleShot(true);
    QObject::connect(&m_timer, &QTimer::timeout, this, [this] { readOnce(); });
}

bool ListSettler::start()
{
    if (!m_latch.watch(m_sender, m_signature.constData()))
        return false;
    m_timer.start(m_policy.gapMs); // an answer may still be filling the list: wait before the first read
    return true;
}

void ListSettler::readOnce()
{
    if (m_finished)
        return;
    // Counted before the read: an answer arriving during the read makes the next read count as a first one.
    const int emitted = m_latch.count();
    const QByteArray now = m_read();
    ++m_reads;
    const bool agrees = m_reads > 1 && now == m_previous && emitted == m_signalsAtPrevious;
    m_previous = now;
    m_signalsAtPrevious = emitted;
    if (agrees || m_reads >= m_policy.maxReads) {
        m_finished = true;
        QObject::disconnect(m_sender, nullptr, &m_latch, nullptr);
        m_done(agrees, m_reads);
        return;
    }
    m_timer.start(m_policy.gapMs);
}

ListVerdict judgeLibraryList(bool filledByClient, bool settled, int count, bool oneMore)
{
    ListVerdict v;
    if (filledByClient) {
        // The single-player client's own list, filled in full before the request call returned.
        v.ok = true;
        v.mayBeIncomplete = false;
        return v;
    }
    v.mayBeIncomplete = true;
    if (!settled) {
        v.error = QStringLiteral(
            "The list changed each time it was read: it was still filling. This says nothing about what is in "
            "your library, and nothing more was sent. The library may still be loading; run again in a minute, or "
            "press Refresh Blueprints in the game.");
        return v;
    }
    if (count == 0) {
        v.error = QStringLiteral(
            "The server's answer listed no designs. That doesn't mean your library is empty, and nothing more was "
            "sent. The library may still be loading (the server's own advice is to wait a few minutes and try "
            "again); run again in a minute, or press Refresh Blueprints in the game. ");
        v.error += oneMore
            ? QStringLiteral("The hook asks once more by itself on your next library command, if the list is "
                             "still empty then; --refresh asks again at any time.")
            : QStringLiteral("The hook has used its automatic requests for this session, or you asked with "
                             "--refresh first, so add --refresh when you run again if you want it to ask.");
        return v;
    }
    v.ok = true;
    return v;
}
