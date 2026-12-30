// SPDX-License-Identifier: MIT
#include "servers.h"

#include "core/mixins.h"
#include "os/os.h"

#include <QAbstractSocket>
#include <QCoreApplication>
#include <QHostAddress>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

namespace mods {

namespace {

// Four numbers from 0 to 255 without zeros before them, and nothing else. 0 for anything else.
quint32 ipv4(const QString& text)
{
    static const QRegularExpression form(QStringLiteral("^(0|[1-9][0-9]{0,2})\\.(0|[1-9][0-9]{0,2})\\.(0|[1-9][0-9]{0,2})\\.(0|[1-9][0-9]{0,2})\\z"));
    const QRegularExpressionMatch m = form.match(text);
    if (!m.hasMatch())
        return 0;
    quint32 all = 0;
    for (int i = 1; i <= 4; ++i) {
        const uint part = m.captured(i).toUInt();
        if (part > 255)
            return 0;
        all = all << 8 | part;
    }
    return all;
}

bool isPrivate(quint32 a)
{
    return a >> 24 == 10 || a >> 20 == (172u << 4 | 1) || a >> 16 == (192u << 8 | 168);
}

using ToName = void (*)(QAbstractSocket*, const QString&, quint16, QIODevice::OpenMode, QAbstractSocket::NetworkLayerProtocol);
using ToAddress = void (*)(QAbstractSocket*, const QHostAddress&, quint16, QIODevice::OpenMode);
const char* const kToName = "_ZN15QAbstractSocket13connectToHostERK7QStringt6QFlagsIN9QIODevice12OpenModeFlagEENS_20NetworkLayerProtocolE";
const char* const kToAddress = "_ZN15QAbstractSocket13connectToHostERK12QHostAddresst6QFlagsIN9QIODevice12OpenModeFlagEE";

// One for the program, as the two functions are. Connections are made on several threads.
struct Block
{
    QMutex lock; // all below
    QStringList listed;
    std::function<void(const QString&)> tell, log;
    const void* owner = nullptr;
    QSet<QString> refused; // one log line each
    bool isTold = false;
    // Set once, before the first call comes.
    void* toName = nullptr;
    void* toAddress = nullptr;
};
Block& block()
{
    static Block* const b = new Block; // never goes: a connection can come until the end
    return *b;
}

// setSocketError and setErrorString are for sockets alone.
struct Open : QAbstractSocket
{
    static void refuse(QAbstractSocket* socket, const QString& why)
    {
        (socket->*(&Open::setSocketError))(ConnectionRefusedError);
        (static_cast<QIODevice*>(socket)->*(&Open::setErrorString))(why);
    }
};

bool passes(QAbstractSocket* socket, const QString& host)
{
    Block& b = block();
    std::function<void(const QString&)> tell, log;
    {
        QMutexLocker locked(&b.lock);
        if (!b.owner || mayConnect(host, b.listed))
            return true;
        if (!b.refused.contains(host) && b.refused.size() < 64) {
            b.refused.insert(host);
            log = b.log;
        }
        if (!b.isTold) {
            b.isTold = true;
            tell = b.tell;
        }
    }
    if (log)
        log(QStringLiteral("no connection to %1: a mod that isn't signed is loaded, and this isn't a private address on `servers` in mods.json").arg(host));
    if (tell && qApp)
        QMetaObject::invokeMethod(qApp, [tell, host] { tell(host); }, Qt::QueuedConnection);
    // The socket stays unconnected, so waitForConnected answers at once. Who waits for a signal gets the one for a server that refuses.
    Open::refuse(socket, QStringLiteral("Connection refused"));
    QMetaObject::invokeMethod(socket, [socket] { Q_EMIT socket->errorOccurred(QAbstractSocket::ConnectionRefusedError); }, Qt::QueuedConnection);
    return false;
}

void toName(QAbstractSocket* socket, const QString& host, quint16 port, QIODevice::OpenMode mode, QAbstractSocket::NetworkLayerProtocol protocol)
{
    if (passes(socket, host))
        reinterpret_cast<ToName>(block().toName)(socket, host, port, mode, protocol);
}

void toAddress(QAbstractSocket* socket, const QHostAddress& host, quint16 port, QIODevice::OpenMode mode)
{
    if (passes(socket, host.toString()))
        reinterpret_cast<ToAddress>(block().toAddress)(socket, host, port, mode);
}

} // namespace

bool mayConnect(const QString& host, const QStringList& listed)
{
    const quint32 to = ipv4(host);
    if (!to || !isPrivate(to))
        return false;
    for (const QString& one : listed)
        if (ipv4(one) == to)
            return true;
    return false;
}

Servers::Servers(QStringList listed, std::function<void(const QString&)> tell, std::function<void(const QString&)> log)
    : m_listed(std::move(listed)), m_tell(std::move(tell)), m_log(std::move(log))
{
}

Servers::~Servers()
{
    Block& b = mods::block();
    QMutexLocker locked(&b.lock);
    if (b.owner != this)
        return;
    b.owner = nullptr;
    b.tell = nullptr;
    b.log = nullptr;
}

bool Servers::block(core::Mixins* mixins, QString* why)
{
    Block& b = mods::block();
    {
        QMutexLocker locked(&b.lock);
        b.owner = this;
        b.listed = m_listed;
        b.tell = m_tell;
        b.log = m_log;
        b.isTold = false;
        b.refused.clear();
    }
    if (b.toName && b.toAddress)
        return true;
    if (!mixins) {
        QMutexLocker locked(&b.lock);
        if (b.owner == this) {
            b.owner = nullptr;
            b.listed.clear();
            b.tell = nullptr;
            b.log = nullptr;
        }
        *why = QStringLiteral("nothing can be changed here");
        return false;
    }
#ifdef _WIN32
    os::Module network = os::loadModule(QStringLiteral("Qt5Network.dll"), true);
#else
    os::Module network = os::loadModule(QStringLiteral("libQt5Network.so.5"), true);
#endif
    const auto take = [&](const char* name, void* mine, void** next) {
        void* f = network ? os::symbol(network, name) : nullptr;
        return mixins->replace(reinterpret_cast<quintptr>(f), mine, next, why);
    };
    const bool ok = (b.toName || take(kToName, reinterpret_cast<void*>(&toName), &b.toName)) &&
                    (b.toAddress || take(kToAddress, reinterpret_cast<void*>(&toAddress), &b.toAddress));
    if (!ok) {
        QMutexLocker locked(&b.lock);
        if (b.owner == this) {
            b.owner = nullptr;
            b.listed.clear();
            b.tell = nullptr;
            b.log = nullptr;
        }
    }
    return ok;
}

} // namespace mods
