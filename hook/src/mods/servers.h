// SPDX-License-Identifier: MIT
// With a mod loaded that isn't signed, the game reaches no server but listed local ones. Both QAbstractSocket::connectToHost of the client's Qt5Network.dll go
// through here then: every connection the client makes, UDP too, is made with one of them. Single player makes no connection.
#pragma once

#include <QString>
#include <QStringList>

#include <functional>

namespace core {
class Mixins;
}

namespace mods {

// Whether a connection may be made: `host` has to be an IPv4 address written as four numbers, in 10.0.0.0/8, 172.16.0.0/12 or 192.168.0.0/16, and on `listed`. A
// name is never looked up, and 127.0.0.1 isn't one of these.
bool mayConnect(const QString& host, const QStringList& listed);

class Servers
{
public:
    // `tell` shows the player one window, once, on the main thread: which mods aren't signed, and which server was refused.
    Servers(QStringList listed, std::function<void(const QString& host)> tell, std::function<void(const QString&)> log);
    // The block stays, as the mods stay loaded; it only says nothing any more.
    ~Servers();
    Servers(const Servers&) = delete;
    Servers& operator=(const Servers&) = delete;

    // From here on, for as long as the program runs. False, with `why`, when the two functions can't be taken: then the caller must not load the unsigned mod.
    bool block(core::Mixins* mixins, QString* why);

private:
    QStringList m_listed;
    std::function<void(const QString&)> m_tell;
    std::function<void(const QString&)> m_log;
};

} // namespace mods
